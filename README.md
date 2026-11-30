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

## Tests

`make check-unit` builds and runs the unit tests with ASan and UBSan.
`make check` adds the tests of the built program. `tests/corpus/run.sh` runs
real pasted commands with dash and bash; with `HERMIT=./hermit`, it checks
hermit against them.
