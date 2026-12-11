# tundra-hermit

Shell of Tundra OS. Its design is in ADR-046 of
[Tundra-OS](https://github.com/CarlosDZ/Tundra-OS).

## Usage

```
hermit [script [argument...]]
hermit -c command [name [argument...]]
hermit --version
```

Without a script, hermit reads its commands from the terminal, or from its
standard input when that is not a terminal.

Variables are lists that are never split, blocks go between braces and a
script stops at its first unchecked failure; the simple commands of POSIX are
taken as they come, to paste commands from elsewhere. ADR-046 has the whole
language.

## The command line

| Key | Writing | Normal mode |
|-----|---------|-------------|
| Enter | Runs the command, or opens a new line while it is not complete | Runs the command |
| Alt + Enter | A new line | |
| Esc | To normal mode | Cancels a command half typed, like `d` |
| Tab | Completes, and shows the choices in a box under the word when there is more than one | |
| Ctrl + Space | Shows the menu | |
| Ctrl + J, Ctrl + K | Move in the menu or the search | |
| Ctrl + R | Searches the shared history | `/` searches it |
| Ctrl + L, Alt + L | Take the suggestion, or a word of it | |
| Up, Down | Lines of the command, then the history of the session | `k`, `j` |
| Ctrl + W, Ctrl + U | Delete a word, or up to the start of the line | |
| Ctrl + C | Cancels the line; Up brings it back | Cancels the line |
| Ctrl + D | Leaves, on an empty line | |
| `?` | | Opens the tome of the command under the cursor with the line loaded; without tome, its `--help` in `less` |

Normal mode follows vim: motions, counts, `d`, `c` and `y` with text objects,
visual mode, `u` and Ctrl + R. As in icevim, `H` and `L` go to the start and
the end, `d`, `D`, `x` and `X` delete without copying, Space `x` and Space `xx`
cut, and `p` in visual mode keeps what was copied.

`!!`, `!$` and `!text` become the command they stand for when Space follows
them; on Enter they are shown first, and a second Enter runs the line.

## History

Every command goes to `~/.local/state/tundra/hermit/history`, shared by all
sessions as it is written, except one that starts with a space. Up walks the
commands of the session, cancelled ones included; the search sees all.

## Jobs

Ctrl + Z stops the command in the foreground; `jobs`, `fg`, `bg`, `kill %1`
and `wait %1` handle the jobs. `exit` with jobs left warns, and a second
`exit` hangs them up, as closing the terminal does. `command &detach` leaves
the session, with its input from `/dev/null` and its output dropped unless it
is redirected.

## Exit status

As every shell, the status of the last command. hermit itself exits with `2` on
invalid usage or a syntax error, and with `1` when it cannot read a script.

A script stops at the first command that fails without a check (`if`, `while`,
`&&`, `||` or `!`) and exits with its status. With `-c`, as on the command
line, hermit goes on after a failure.

## Configuration

On a terminal, hermit reads `/etc/tundra/hermit` and then
`~/.config/tundra/hermit`, in the format of tundra-libconf. Scripts and `-c`
read neither. There is no startup script.

```
prompt = "[{user}@{host}] {dir} ({git}) {mark >>} "

abbr {
	gco = git checkout
}

env {
	EDITOR = icevim
}
```

| Key | Meaning |
|-----|---------|
| `prompt` | The prompt, quoted to keep its spaces |
| `abbr` | Abbreviations: the word, typed as a command and followed by Space or Enter, becomes its value on the line |
| `env` | Variables exported to every program |

The prompt fills `{user}` (red for root), `{host}` (the name of the system),
`{dir}` (the folder, with `~` for home), `{git}` (the branch inside a git
repository), `{status}` (the status of the last command when it failed),
`{mark text}` (the text, red when the last command failed) and `{fn name}` (the
first line printed by the function `name`). An empty hole takes the space after
it, and the brackets around it, `()` or `[]`, as well. Without `prompt`, it is
`"[{user}@{host}] {dir} ({git}) {mark >>} "`. The prompt is bold, and it and the
output of each command are marked with OSC 133.

An `alias name='value'` makes an abbreviation too.

hermit gives its children `HERMIT_LINE`, a file in `$XDG_RUNTIME_DIR`. The
command tome leaves there comes back in the next line, or in place of the
command `?` opened, with the cursor on its first `<mark>`; typing replaces the
mark.

## Functions

`~/.config/tundra/hermit-fn/name` holds `fn name { … }`, and is read the
first time `name` is called. Like the configuration and the completion files,
it is read only if its owner is root or the user and nobody else can write it.

## Completion files

The options, subcommands and arguments of a program come from its tome:
`name.tome`, or `name-sub.tome` for a subcommand, in
`~/.local/share/tundra/tome/` first, then `/usr/share/tundra/tome/`. Without a
tome, they come from its completion file, and otherwise from its man page. A
completion file per program, named after it, in the format
of tundra-libconf: `~/.config/tundra/hermit-complete/` first, then
`/usr/share/tundra/hermit/complete/`. A file is read only if its owner is root
or the user and nobody else can write it, since its `run` commands are run.

```
option = --version Print the version
sub = checkout Switch branches

checkout {
	run = "git for-each-ref '--format=%(refname:short)' refs/heads"
	option = -b Create a branch
}
```

| Key | Meaning |
|-----|---------|
| `sub` | A subcommand: its name, then an optional description |
| `option` | An option: its name, then an optional description |
| `run` | A command of hermit whose output lines are the arguments |
| `files` | `yes`, `no` or `dirs`: whether files are offered too |

Top-level keys are for the program; a block named after a subcommand holds the
keys for its arguments. Without `option` lines, options come from the man page
of `program-subcommand` or of `program`.

## Tests

`make check-unit` builds and runs the unit tests with ASan and UBSan.
`make check` adds the tests of the built program. `tests/corpus/run.sh` runs
real pasted commands with dash and bash; with `HERMIT=./hermit`, it checks
hermit against them.
