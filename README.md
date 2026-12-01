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
prompt = "{dir} {git} {status}> "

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

The prompt fills `{dir}` (the folder, with `~` for home), `{git}` (the branch
inside a git repository), `{status}` (the status of the last command when it
failed) and `{fn name}` (the first line printed by the function `name`). An
empty hole takes the space after it. Without `prompt`, it is
`"{dir} {git} {status}> "`. The prompt and the output of each command are
marked with OSC 133.

An `alias name='value'` makes an abbreviation too.

## Functions

`~/.config/tundra/hermit-fn/name` holds `fn name { … }`, and is read the
first time `name` is called. Like the configuration and the completion files,
it is read only if its owner is root or the user and nobody else can write it.

## Completion files

The options and subcommands of a program come from its completion file, and
otherwise from its man page. A file per program, named after it, in the format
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
