# Bruce Shell

A small, hand-rolled line-oriented shell interpreter, intentionally a basic
subset of bash rather than a full reimplementation. Parsing is split from
execution: `shell_parser.c` tokenizes a line into a flat list of
`shell_command_t` on `;` / `&&` / `||` / `|` / newline and later
word-splits/expands one command; `shell_executor.c` runs that flat list
respecting connector short-circuit semantics; `shell_compound.c` is a
recursive-descent layer on top of the same flat-command-list representation
that understands multi-line constructs (`if`, `for`, `while`, function
definitions) by raw-text keyword matching in command position.

## Implemented

**Commands and connectors**
- `;` sequencing, `&&` / `||` short-circuiting, `|` pipes (any number of
  chained hops, e.g. `a | b | c`), `&` backgrounding (see Job control below).
- `>` / `>>` output redirection to a file, for an external command only (see
  below).
- Multi-line input: a bare newline is treated as `;`, so a whole multi-line
  construct parses as one flat command list.
- Comments: a `#` at the start of a word begins a comment running to the end
  of that physical line (a `#` glued onto other text, e.g. `foo#bar`, is not
  special, same as bash). Works inside `if`/`for`/`while`/function bodies
  too, not just at top level.

**Quoting and expansion**
- Single quotes (`'...'`, no expansion), double quotes (`"..."`, `$`
  expansion still happens inside), and backslash-escaping of the next
  character.
- Variable expansion: `$NAME`, `${NAME}`, `$0`..`$9` (single digit only,
  bash-style — `$10` is `$1` followed by a literal `0`), `$#` (positional
  argument count), `$?` (last exit status), `$!` (PID of the most recent
  `cmd &`/`func &`, see Job control below; empty/0 until the first one), `$$`
  (this shell's own PID, `process__current_id()`, always set). An unset
  variable or unset positional parameter expands to empty string.
- Command substitution: `$(...)` and `` `...` ``, recognized unquoted and
  inside double quotes (only single quotes suppress it, same as `$NAME`) and
  nestable. Its content runs as a nested `shell -c` child process (see
  `shell_executor__run_substitution()` in `shell_executor.c`) — a real,
  separate process, not bash's copy-on-write subshell: it sees exported
  variables and the filesystem, but never the calling shell's own unexported
  variables or function definitions. Trailing newlines are stripped from the
  captured output, and — like a plain `$NAME` expansion — the result is never
  itself word-split. A nonzero exit discards whatever the substitution
  printed, matching `>`/`>>` and `|`'s existing discard-on-failure rule (see
  below) rather than keeping partial output.
- Arithmetic expansion: `$((...))` as a *word* (e.g. `echo $((1 + 2))`),
  alongside the standalone `((...))` statement form (see below). Recognized
  the same way as `$(...)` command substitution — a `$(` span whose content
  is itself wrapped in one more matched pair of parens is unambiguously the
  doubled-paren arithmetic form, since this shell has no subshell `(...)`
  command grouping to disambiguate against. Unlike `$(...)`, this never
  spawns a nested process: it's evaluated in place against this shell's own
  variables by the same evaluator the statement form uses (see
  `shell_executor__eval_arith_word()` in `shell_executor.c`), so an
  assignment inside it (`$((x = 5))`) is a real side effect on `$x` here, not
  something scoped to the expansion.
- Brace (comma-list) expansion: `{a,b,c}` (`shell_brace.c`) — purely
  textual, and runs strictly before every other kind of expansion in this
  list, on the word's raw, still-unquoted-and-unexpanded text, same as bash.
  Sibling groups in one word combine as a cartesian product (`{a,b}{1,2}` ->
  `a1 a2 b1 b2`), and a group can nest inside another (`{a,{b,c}}` -> `a b
  c`). A `{...}` with no top-level comma (`{foo}`) isn't a group at all —
  left completely literal, braces included, same as bash; there's no
  `{1..5}`/`{a..e}` range spelling, only comma-lists. Quoting (single,
  double, or backslash) suppresses this, matching pathname expansion's own
  quoting rule below. Since brace expansion's *results* still go through
  ordinary word splitting afterward, an unquoted space inside one
  alternative (`{a b,c}`) still ends up as two separate words, same as
  bash's own `echo {a b,c}` -> `a b c`.
- Pathname (glob) expansion: `*`, `?`, `[...]`/`[!...]`/`[^...]`
  (`shell_glob.c`) — real filesystem matching (`storage__list()`), not
  `case`'s own separate, non-filesystem pattern matcher (see the Compound
  commands section below), applied to an unquoted word with no quoting or
  backslash-escaping anywhere in it (matching bash's rule that a quoted or
  escaped glob character is always literal) that also doesn't merely look
  like a `NAME=value` assignment (an assignment's RHS is never
  glob-expanded, quoted or not). A pattern can have a wildcard path
  component that isn't the last one (`s*/inner.txt`), each matched one
  component at a time; a wildcard never matches a name starting with `.`
  unless the pattern component itself starts with `.` too (dotfiles hidden
  from wildcards by default, like bash); results are sorted the way bash's
  own glob results are, and mirror the literal absolute/relative shape the
  pattern itself was written with (`$PWD` is resolved only internally, for
  the actual `storage__list()` calls, not grafted onto the output). A
  pattern that matches nothing is left completely unchanged as one word —
  not an error, not dropped — same as nullglob-off bash. Runs after brace
  expansion, so each brace alternative is glob-expanded independently.
- **Not implemented:** tilde expansion (`~`), `$@`/`$*` (real multi-word
  splitting semantics for these needs the word-expansion engine itself to be
  able to yield more than one argv word per `$`-expansion, which
  `shell_parser__process_word()` doesn't support yet), and here-strings
  (`<<<`). Here-docs (`<<`) and input redirection (`<`) *are* implemented —
  see the Redirection section below.

**Job control** -- `cmd &` (an external command) or `func &` (a shell
function) launches without waiting: the shell prints `[N] PID` and moves
straight on to the next command. A function backgrounds as a subshell (a
fresh `shell -c '...'` process running just that call), the same isolation
`$(...)`/`` `...` `` command substitution already uses -- variables it sets
never leak back into the calling shell, and it only sees exported variables
and the filesystem, not the caller's own unexported variables or sibling
function definitions. `jobs` lists still-running background jobs; `wait`
(bare) blocks for all of them, `wait %N`/`wait PID` for just one, returning
its real exit status; `$!` expands to the most recently backgrounded PID. A
finished job is reported (`[N]+ Done`/`Exit <code>`/`Killed`) right before the
next prompt. `kill` is a builtin here too, same as in real bash (not an
external program -- precisely so it can resolve `%N` against this shell's own
job table): `kill %N` signals a tracked job, `kill PID` any live process
whether or not it's tracked, both defaulting to TERM; `-s SIGNAL` or a bare
`-SIGSPEC` token (name or number, case-insensitive, optional `SIG` prefix)
picks a different one. A bad target or signal is reported and, for multiple
targets, doesn't stop the rest -- `kill` only returns 0 if every target was
signaled. `fg %N`/`fg PID` brings a job to the foreground: it prints the
job's command line (same text `jobs` would show) then blocks for it the same
way `shell_executor__wait` blocks for any other foreground command (so
Ctrl+C relays to it too), returning its real exit status; a bare `fg` (no
job spec) picks the most recently backgrounded job still tracked -- there's
no bash-style `%+`/`%-` current/previous marker, just the job table's own
append order. `bg %N`/bare `bg` resolves a target the same way but never
blocks: it only does something to a job that's actually paused, resuming it
and printing `[N]+ CMD &`; nothing in this shell itself ever pauses a job
(there's no Ctrl+Z/SIGTSTP here), so `bg` is only useful against a job some
other caller paused via `process__pause()`, and reports "already in
background" for anything else. `disown %N`/bare `disown` drops a job from
the table without touching the process itself -- it keeps running, but
`jobs`/`wait`/the next prompt's completion message no longer know about it.
All three report "no current job" (bare, nothing to pick) or "no such job"
(unresolvable target) and return 1 rather than silently doing nothing.
**Not implemented:** backgrounding a pipeline (`a | b &`), a
builtin (`cd &`), or a redirected command -- all rejected with an error
rather than run silently in the foreground. A trailing `&` on a whole
compound construct (`if ...; fi &`, `for ...; done &`) is not recognized at
all yet (no error, no effect) -- only a single external command or function
call can be backgrounded in this first pass.

**Ctrl+C** -- `terminal_app.c` turns it into a real `SIGINT` (`process__signal`)
on the shell rather than forwarding it as a byte, like a cooked tty's INTR
key. A foreground external command gets it relayed by `shell_executor__wait`,
same as `kill`; with nothing running, the shell aborts the line being typed
and shows a fresh prompt instead of exiting (matching bash), via
`process__clear_signal()`. `stty raw` opts a program (e.g. `ssh`, `tcp`) out
of this so it gets the literal `^C` byte instead.

**Ctrl+D** -- same as bash: on an empty prompt it's end-of-input and exits
the interactive shell (with the last command's exit status); on a non-empty
line it just deletes the character under the cursor, like Delete.

**`trap ACTION SIGSPEC...`** -- runs ACTION (a shell command string, run
through the normal parser/executor exactly as typed) when SIGSPEC fires.
SIGSPEC is `EXIT`/`0`, or `INT`/`TERM` by name (optional `SIG` prefix,
case-insensitive) or number (`2`/`15`) -- same convention `kill`'s own
signal spec already uses. `KILL`/`9` is rejected (`invalid signal
specification`), not silently accepted: it isn't catchable, matching real
`kill(2)`/`trap`. `ACTION` of `-` resets SIGSPEC back to the default
disposition instead of setting a literal `-` action; `''` (empty string) is
"set but do nothing" -- distinct from never trapping at all, since it still
shows up in a bare `trap`'s listing and a later `trap - SIGSPEC` on it is
meaningful. A bare `trap` lists every currently-set trap, one per line, in
bash's own `trap -- 'ACTION' SIGSPEC` format; `trap -l` lists the three
recognized names. The `EXIT` trap fires exactly once, right when this
shell's own run actually ends -- falling off the end of a script, an
interactive session's last prompt (Ctrl+D or the `exit` builtin), or a `-c`
command finishing -- whichever one of those applies. If the `EXIT` trap
itself calls `exit N`, that overrides the run's real exit status, the same
override bash does; if it doesn't, the real status stands. `INT`/`TERM`
traps fire wherever this shell already polls for a live signal: the idle
prompt between commands, and each iteration of a `while`/`until`/`for` loop
(`shell_compound__loop_should_stop()`) -- **not** while a plain foreground
external command is running outside of a loop, since `shell_executor__wait()`
has no `shell_state_t*` to consult and so has no way to know a trap exists;
an untrapped INT/TERM there still gets the old default handling (relayed to
the child, or ending this shell). Threading trap state through
`shell_executor__wait()` would be a larger refactor, out of scope here. A
trap action that itself runs `break`/`continue` isn't specially unwound
back into the loop it interrupted -- an edge case left unhandled.

**`printf FORMAT [ARGUMENT...]`** -- bash-compatible formatted output.
FORMAT is first backslash-unescaped (`\\`, `\a \b \e \f \n \r \t \v`, `\"`,
`\NNN` 1-3 octal digits, `\xHH` 1-2 hex digits; an unrecognized `\X` is left
as literal `\X`), then scanned left to right: literal text passes through
unchanged, `%%` emits a literal `%` and consumes no ARGUMENT, and every other
`%...` conversion consumes one ARGUMENT (or `""` if none are left -- `%d`
and the other numeric conversions then parse that empty string as `0`,
rather than erroring). Flags (`-+ 0#`), a width, and a `.precision` are all
accepted and passed straight through to the underlying `vsnprintf` via a
reconstructed sub-format; only a literal numeric width/precision is
supported, not `*` (dynamic width/precision from an ARGUMENT) -- that's
rejected as an invalid format, same as an unrecognized conversion character.
Conversions: `%s` (the ARGUMENT as-is), `%b` (the ARGUMENT with its own
backslash escapes additionally decoded, same table as FORMAT's), `%c` (just
the ARGUMENT's first character, or nothing at all if the ARGUMENT is empty),
`%d`/`%i` (signed), `%o`/`%u`/`%x`/`%X` (unsigned, given ARGUMENT is parsed
via `strtol(text, &end, 0)` -- so `0x`/`0`-prefixed ARGUMENTs are read in
hex/octal, matching `shell_arith.c`'s own numeric-argument convention). If
FORMAT contains at least one argument-consuming conversion, it's rerun
against whatever ARGUMENTs are left over once it's been scanned once fully,
same as bash; with none, it always runs exactly once no matter how many
ARGUMENTs were given (`printf 'plain\n' ignored extra` prints `plain` once).
Not implemented: `-v NAME` (assign to a shell variable instead of writing to
stdout), any floating-point conversion (`%e %f %g` etc.), and the
`%(FORMAT)T` strftime conversion.

**Builtins** (`shell_builtins.c`)
- `echo`, `printf`, `true`, `false`, `cd`, `set`, `unset`, `export`, `local`,
  `clear`, `reset`, `help`, `exit [N]`.
- `emit KEY...`: presses each key for the app in front, in the shell's own
  process (`input__press()`); keys are named as hotkeys name them
  (`input__code_by_name()`: UP, DOWN, LEFT, RIGHT, SELECT/OK/ENTER,
  BACK/EXIT/ESC, MENU, HOME, PREV, NEXT, BTN_A, ...).
- `test` / `[` / `[[`: `-eq -ne -lt -le -gt -ge` (integer comparison),
  `=` / `!=` (string comparison), `-z` / `-n` (empty/non-empty), `-e -f -d
  -r -w -x` (file tests, resolved against `$PWD` like any other path
  argument), and `-a` / `-o` (logical AND/OR of chained tests, `-a` binding
  tighter than `-o`, same as bash). `[[ ... ]]` additionally accepts `&&` /
  `||` in place of `-a` / `-o` -- the parser keeps a `[[ ... ]]` command flat
  (not connector-split) so they reach `test`/`[`/`[[`'s shared evaluator as
  ordinary operands, same as `-a`/`-o` do. No `!`, no parenthesized groups,
  no `[[ ]]` pattern/regex matching, no `-lt`-style operators on `[[`'s
  `<`/`>`. This filesystem has no per-file permission bits, so `-r`/`-w`/`-x`
  are real open-for-read/open-for-write/traversability probes rather than
  aliases for `-e`, but in practice will agree with `-e` for anything that
  exists; `-x` mirrors `-d` for directories and `-r` for files, since there's
  no executable-bit concept at all here.
- `break [N]`: multi-level loop break, matching bash's `break N`.
- `continue [N]`: multi-level "skip to the next iteration", matching bash's
  `continue N` -- `continue N` unwinds N-1 enclosing loops the same way
  `break N` does, then lets the Nth (target) one move on to its next
  iteration instead of stopping it; for a C-style `for`, that still runs the
  loop's own increment clause first, exactly as if the body had simply
  finished normally.
- `return [N]`: only valid inside a function call (an error otherwise, like
  bash's "return: can only \`return' from a function"). Stops the function
  immediately -- unwinding any of its own nested `if`/loop constructs on the
  way out, but never reaching past the call itself into whatever called it --
  and sets the call's exit status to `N`, or to `$?`'s current value if `N`
  is omitted.
- `shift [N]`: shifts the positional parameters (`$1..`) left by `N` (default
  1), decrementing `$#` to match; `N=0` is a no-op, and `N` greater than `$#`
  is an error (bash's "shift count out of range") that leaves them untouched.
- `read [NAME...]`: reads one line from stdin; with no names the line is
  stored in `$REPLY`; with names, splits on whitespace and the last name
  gets the remainder of the line (bash field-splitting behavior). No `-p`,
  `-r`, `-a`, `-t`, etc.
- All builtin names are reserved as command words (see
  `s_shell_builtin_names[]` in `shell_builtins.c`).

**Redirection — `>` / `>>` / `<` / here-docs** (`shell_parser.c`,
`shell_executor.c`, `shell_app.c`)
- A single, trailing `> file` or `>> file` on an external command, a
  builtin, or a shell function: `>` truncates/creates the file, `>>`
  creates/appends. A single, trailing `< file` is likewise supported on all
  three, feeding the file's whole content to the command's stdin, and can be
  combined with a `>`/`>>` on the same command (`sort < in.txt > out.txt`).
  Either target undergoes the same quoting/escaping/`$` expansion as any other word
  (`wifi scan >> "$LOG_DIR/wifi.txt"` works), and a relative target resolves
  against `$PWD` the same way `cd`'s argument does. A bare `> file` /
  `>> file` with no command at all just creates/truncates the file, same as
  bash's `: > file` idiom; a bare `< file` with no command just checks the
  file can be opened.
- Implementation: a plain `>`/`>>` redirection with no `<`/here-doc input
  streams an **external command's** stdout straight to the file as it runs
  (`shell_executor__stream_external_to_file()`), rather than buffering it
  first — so, unlike a `NAME=value`-prefixed command, it keeps whatever
  partial output the command wrote before exiting nonzero, matching bash. A
  `<`/here-doc-fed command combined with a `>`/`>>` is the one case that
  still buffers the output in memory first and writes it out once the
  command finishes (`shell_executor__external_with_input()`), the same
  mechanism `|` piping uses — so it shares that path's existing
  `NAME=value`-dropped, discard-partial-output-on-failure limitations. A
  `<`/here-doc-fed command with no `>`/`>>` of its own instead relays its
  output live, exactly like a non-redirected external command. A **builtin
  or shell function** has no separate child process to stream/relay from at
  all — it runs in-line on the shell's own task — so `>`/`>>` on one of
  those instead temporarily reroutes the shell's *own* current session into
  a private capture session (`shell_executor__builtin_redirected()`,
  `stdio__session_capture_self()`/`_release_self()` in `core_sdk/stdio.h`),
  runs it, and writes whatever got captured once it returns; this always
  fully buffers (there's nothing to stream until the call has already
  finished) and nests correctly for a function whose own body redirects
  another builtin/function. A `<`/here-doc feeding a builtin's or function's
  *input* works the same way in reverse (`shell_executor__builtin_with_input()`):
  the whole file/heredoc body is preloaded into the private capture session's
  input side via `stdio__session_write_input()` *before* the call is made,
  since — unlike a real child process's session — nothing services it
  concurrently once the call is blocked inside its own
  `stdio__read()`/`stdio__read_line()` (e.g. the `read` builtin). That caps
  the fed input at whatever the stdio session's input queue can hold in one
  shot — comfortably enough for `read`'s usual "one line" use, but not a
  generic streaming input; anything bigger is reported as a clear error
  (`input too large to redirect into a builtin or function`) instead of
  being silently truncated or left to hang. Once queued,
  `stdio__session_close_input()` (`core_sdk/stdio.h`) marks that as the
  entirety of the input, so a read past the end of it (a function calling
  `read` twice with only one line on hand, say) gets a clean end-of-input the
  moment the queue actually empties, instead of a blocking
  `stdio__read()`/`stdio__read_line()` polling forever for bytes nothing will
  ever add.
- Only one input and one output redirection per command are recognized, and
  they must trail the command (`cmd arg1 arg2 > file`, not
  `cmd > file arg2`); a second `>`/`<`/here-doc marker, or trailing text
  after a target, is a syntax error rather than being silently misparsed. A
  command can carry `<` or a here-doc, never both (they're two ways of
  sourcing the same stdin).
- The output operator also accepts bash's numbered-file-descriptor and
  combined-stream spellings: `1>`/`1>>` (explicit stdout, same as `>`/`>>`),
  `2>`/`2>>` ("stderr"), and `&>`/`&>>` (both). BruceOS's stdio model has
  exactly one output stream per process — there is no real separate stderr to
  redirect independently of stdout (see `core_sdk/stdio.h`) — so all of these
  collapse to exactly the same behavior as a plain `>`/`>>` on that one
  stream: `cmd 2> file` and `cmd > file` do the same thing, and `cmd 2>&1`
  (a dup-fd target, also accepted; any fd other than 1 or 2 is a syntax
  error) has nothing left to do since stdout already carries everything a
  real shell would call stderr. This makes the common `cmd > file 2>&1`
  idiom for "capture everything into one file" work as expected, and lets a
  bash script's `2>`/`&>`/`2>&1` redirections parse and run instead of being
  rejected outright — just without bash's actual stream-separation semantics.
  (`shell_parser__redirect_op_prefix()`/`shell_parser__at_output_redirect()`
  in `shell_parser.c`.)
- Here-docs (`<<DELIM`, `<<-DELIM`, and their single-/double-quoted-delimiter
  forms) are **script-files-only** (`shell__run_script()` in `shell_app.c`):
  a script's body-collection reads the following raw lines up to the
  terminator before ordinary parsing resumes, the same way a real shell's
  line reader would, but the interactive prompt and a re-parsed function body
  have no such reader, so a `<<` there reports a clear "not supported here"
  error rather than misbehaving. An unquoted or double-quoted delimiter
  `$`-expands the body the way a double-quoted word would (substitutions run,
  but the result is never word-split or globbed); a single-quoted delimiter
  keeps the body completely literal. `<<-` strips each body line's (and the
  terminator's) leading tabs before comparing, matching bash.
- A standalone `((...))` statement accepts `>`/`>>`/`<`/here-doc too, the
  same "nothing actually consumes it" way a bare `> file`/`< file` with no
  command at all already does: `((...))` reads no stdin and writes no
  stdout of its own, so a `>`/`>>` target is just created/truncated (or left
  unappended-to), and a `<`/here-doc target is only ever validated (or, for
  a here-doc, simply discarded — its body was already read regardless), not
  read from. An arithmetic error (division by zero, a syntax error, ...)
  skips the output target entirely rather than truncating it and then
  failing. A `<`/here-doc on a piped command's stage is still rejected —
  that's the one place a redirected input genuinely has nowhere to go, since
  a pipe stage's stdin is already spoken for by the previous stage's output.
- **Not implemented:** here-docs outside a script file, here-strings
  (`<<<`), and multiple/chained redirections of the same direction (e.g.
  `cmd > a > b`, or `cmd 2> a > b` — two *file-target* output redirections on
  one command is still a syntax error, whether or not either is fd-numbered).

**Arithmetic — `((...))`** (`shell_arith.c`, `shell_arith.h`)
- A standalone recursive-descent evaluator, usable as its own statement,
  inside `if`/`while` conditions, and as a C-style `for` header. Status is 0
  (true) if the result is non-zero, 1 otherwise, matching bash.
- Assignment `=` and compound assignment `+= -= *= /= %=` to shell
  variables; pre/post `++`/`--`; unary `+ - !` `~`; the usual C-like
  precedence chain for `* / %`, `+ -`, shifts `<< >>`, relational
  `< <= > >=`, equality `== !=`, bitwise `& ^ |`, logical `&& ||`, and
  parenthesized grouping.
- The tokenizer (`shell_parser.c`) tracks `((...))` spans so that `;`,
  `&&`, `||`, `|`, `<`, `>` inside them are left as literal text instead of
  being parsed as shell connectors/redirection — needed for
  `for ((i=0;i<10;i++))` and `(( a < b ))`.
- The text inside `((...))` is evaluated as-is, *not* run through the normal
  `$`-word-expansion pass — variable references there are resolved directly
  by the evaluator, with a leading `$` accepted but optional (`((x = x + 1))`
  and `((x = $x + 1))` both work). Consequently only names shaped like a
  shell identifier (`[A-Za-z_][A-Za-z0-9_]*`) are usable inside `((...))`:
  positional parameters (`$1`, `$2`, ...) do **not** parse there, since they
  don't start with a letter/`_`. Copy one into a named variable first
  (`n=$1`) and use `n` inside the arithmetic.
- **Not implemented:** the ternary operator `?:`, comma operator, array
  subscripts, and floating point (everything is `long`).

**Control flow** (`shell_compound.c`)
- `if` / `elif` / `else` / `fi`, with any command list (including `test`,
  `[[`, or `((...))`) as the condition.
- `for NAME in WORD...; do ...; done` (word-list form) and
  `for ((init; cond; incr)); do ...; done` (C-style form, empty segments
  allowed, e.g. `for ((;;))`). `for NAME; do ...; done` with no `in` clause
  iterates the current function's positional parameters (`$1..`).
- `while COND; do ...; done`, and `until COND; do ...; done` (the same loop,
  just stopping when `COND` succeeds instead of when it fails).
- Loops cooperatively yield each iteration (`runtime__delay(0)`) and check
  `process__current_signal()` so they don't starve the scheduler or ignore
  cancellation/kill.
- `break [N]`/`continue [N]` unwind N enclosing loops without corrupting an
  outer `if`/`for`/`while`'s own parse-position bookkeeping, even when either
  fires mid-branch with more structure still ahead (verified by a dedicated
  regression case in the selftests).
- Function definitions: `NAME() { ... }`, `NAME () { ... }`, and
  `function NAME { ... }`. Functions get their own `$0`/positional
  parameters (`$1..$9`, `$#`) for the duration of the call, and ordinary
  variables are dynamically scoped only insofar as `local` (see below) is
  used to shadow them — a variable set inside a function with no `local` is
  visible everywhere after the call returns, same as bash. Recursion works
  (positional parameters are saved/restored per call); the `factorial`
  example below still uses the accumulator-passing style (each level only
  reads its own arguments *before* recursing and does nothing with global
  state after the recursive call returns) for illustration, though `return`
  (see `return [N]` above) works fine for this too. A function's exit status,
  absent an explicit `return`, is simply whatever its last executed command's
  status was, same as a plain script.
- `local NAME[=value]...`: only valid inside a function call (an error
  otherwise, like bash). Shadows the name for the rest of that call --
  including any call it makes in turn, since this is bash's usual *dynamic*
  scoping on the same flat variable table, not lexical -- and reverts to
  whatever it held before (or is removed entirely, if it did not exist
  before) the instant the call returns. A bare `local NAME` with no
  `=value` starts out empty, same as bash.
- `case WORD in PATTERN[|PATTERN...]) commands ;; ... esac`, with an
  optional leading `(` before a clause's first pattern (`(pattern) cmd ;;`).
  A clause's body can itself span multiple `;`/`&&`/`||`-joined commands and
  contain nested `if`/`for`/`while`/`case` constructs, same as any other
  compound body. `WORD` and every pattern are expanded like inside double
  quotes (variables/`` `$(...)` ``/`$((...))` substitute, but the result is
  never word-split or filesystem-globbed), and patterns are matched
  left-to-right, lazily -- a later, never-reached pattern's own `$(...)`
  side effects never run, and neither does its own body once an earlier
  clause has already matched. Falls through to no match (status `0`, same
  as bash) if nothing matches and there's no `*)` catch-all. Pattern
  matching supports `*`, `?`, and `[...]`/`[!...]`/`[^...]` (with `lo-hi`
  ranges and a leading `]` treated as a literal member) -- the same glob
  syntax `[[ ]]` pattern matching would use if implemented (see
  `shell_condition.c`), but scoped only to `case`'s own string-vs-pattern
  comparison, not real filesystem pathname globbing (see "Pathname (glob)
  expansion" above). Quoting a pattern does not suppress its glob metacharacters'
  specialness -- `WORD`/pattern expansion strips escaping the same way
  `shell_parser__words()`/`shell_parser__expand_text()` already do
  elsewhere, so e.g. `case x in "*") ... ;; esac` still matches anything, a
  documented limitation shared with this shell's other quoting gaps.
  `;&`/`;;&` fallthrough is not implemented -- every clause ends at `;;`.
- **Not implemented:** `select`, subshells `(...)`, process substitution,
  and command grouping with `{ ...; }` used as a value (only as a function
  body).

## What's left to implement

Roughly in order of how often bash scripts actually use them:
- `$@`, `$*` (see the Quoting and expansion section above for why -- `$$`
  and `$!` are implemented).

## Example

A script exercising most of the above at once: recursive functions (via the
accumulator trick, for illustration), C-style and word-list `for`, `while` +
`read`, nested loops with `break 2`, and `((...))` arithmetic including the
"copy `$N` into a name first" rule.

```sh
factorial() {
    acc=$1
    n=$2
    if [ $n -le 1 ]; then
        FACT=$acc
    else
        ((next_acc = acc * n))
        ((next_n = n - 1))
        factorial $next_acc $next_n
    fi
}

is_prime() {
    n=$1
    PRIME=1
    if [ $n -lt 2 ]; then
        PRIME=0
    else
        for ((d = 2; d * d <= n; d++)); do
            ((rem = n % d))
            if [ $rem -eq 0 ]; then
                PRIME=0
                break
            fi
        done
    fi
}

echo "== factorials =="
for k in 1 2 3 4 5 6 7; do
    factorial 1 $k
    echo "$k! = $FACT"
done

echo "== primes under 30 =="
for ((m = 2; m < 30; m++)); do
    is_prime $m
    if [ $PRIME -eq 1 ]; then
        echo $m
    fi
done

echo "== multiplication table, stops once a cell exceeds 25 =="
for ((row = 1; row <= 9; row++)); do
    for ((col = 1; col <= 9; col++)); do
        ((cell = row * col))
        if [ $cell -gt 25 ]; then
            break 2
        fi
        echo "$row x $col = $cell"
    done
done

echo "== guess the number (1-100), type 'quit' to give up =="
target=42
attempts=0
while true; do
    read guess
    if [ "$guess" = "quit" ]; then
        echo "the number was $target"
        break
    fi
    ((attempts++))
    if [ $guess -eq $target ]; then
        echo "correct in $attempts tries!"
        break
    elif [ $guess -lt $target ]; then
        echo "too low"
    else
        echo "too high"
    fi
done
```

`factorial` and `is_prime` both start by copying their positional parameter
into a plain named variable (`n=$1`) — required, since `$1` can't appear
inside `((...))` directly. `factorial` passes an accumulator (`acc`) down
through the recursion and only sets `FACT` at the base case; every returning
frame does nothing further, so the shared global `acc`/`n` being overwritten
by deeper calls is harmless. The multiplication table's `break 2` unwinds
both the `col` and `row` loops as soon as one cell exceeds 25, rather than
just skipping the rest of the current row.

## Selftests

`src/modules/selftest/shell_test.c` covers the language layer end-to-end
against real firmware output (via `stdio__session_*` + `app_runner__run`):
`selftest__run_shell_language_case`, `..._script_case`,
`..._control_flow_case` (also `-o`, `[[ ... ]]`'s `&&`/`||` -- including that
`&&`/`-a` binds tighter than `||`/`-o` -- and, via the
`selftest__shell_condition_file_tests()` helper, the `-e -f -d -r -w -x`
file-test operators against a real file and directory under `/apps`,
including `$PWD`-relative resolution and that `-w`'s probe never disturbs the
file's existing contents), `..._local_case`, `..._command_substitution_case`,
`..._arith_word_case`, `..._output_redirect_case`, `..._builtin_redirect_case`
(`echo`/a shell function redirected to a file, plus `<` alone and combined
with `>` on both a plain builtin and a function, a second `read` past the
input's one line proving `stdio__session_close_input()` ends it cleanly
instead of hanging, and the missing-target error path -- content that traces
back to the redirected input isn't compared byte-for-byte under
`CONFIG_BRUCE_QEMU_TEST_MODE`, same reasoning as `..._pipe_redirect_case`),
`..._pipe_early_exit_case` (a pipe destination that exits without ever
reading its `--stdin-size N` bytes -- here, a real external command,
`ping`, given no host -- doesn't hang `shell_executor__pipe_write()`'s
input-feeding loop forever the way it used to once nothing is left to drain
that destination's now-permanently-full input channel, and the destination's
own diagnostic still reaches the redirected output instead of being
silently discarded once it's known to be gone),
`..._input_redirect_case`, `..._arith_redirect_case` (`>`/`>>`/`<` on a
standalone `((...))`, and that an arithmetic error skips the output target),
`..._heredoc_case`, `..._cat_interactive_case` (bare `cat`'s
Ctrl+D-terminated interactive stdin, layered on `stdio__read_line()` --
see `bnu_fs_app.c`'s `bnu__cat_interactive()`), `..._multiline_case` (also
the only case exercising a `#` comment, inside a function body),
`..._loops_case` (arithmetic,
both `for` forms, `while`, `break`, `break N`, and the break/catch-up
regression), `..._case_case` (`case`/`esac`: multiple clauses, `|`-separated
alternative patterns spanning several plan entries since `shell_parser__plan()`
tokenizes a top-level `|` as an ordinary pipe, glob wildcards, a `*)`
catch-all, no-match-no-catch-all falling through to status `0`, `WORD`/pattern
expansion not word-splitting, lazy pattern evaluation never running a later
clause's own `$(...)` side effects, nested `case`-in-`case` and `case`-in-loop,
and malformed-construct errors), `..._glob_case` (real pathname expansion
against a scratch directory under `/apps`: `*`/`?`/`[...]` matches sorted
like bash's own, a no-match pattern left unchanged, dotfiles hidden from a
wildcard unless the pattern itself starts with `.`, a multi-component
pattern, an assignment word's RHS never expanded, and quoting/backslash-
escaping suppressing expansion even for a variable whose value is itself a
glob metacharacter), `..._brace_case` (`{a,b,c}` comma-lists, sibling groups
combining as a cartesian product, a nested group, a comma-less `{foo}` left
literal, quoting/escaping suppressing it, and a brace group combined with a
glob metacharacter in the same word, reusing `..._glob_case`'s own fixture
directory), `..._read_case`, `..._stdio_inheritance_case`,
`..._tty_size_case`, `..._interrupt_case` (Ctrl+C), and `..._eof_case`
(Ctrl+D on the shell's own prompt, ending the shell -- not to be confused
with `..._cat_interactive_case`'s Ctrl+D, which ends a child's stdin read
instead).

`..._trap_case` covers `trap`: bare `trap`/`trap -l`, rejecting an unknown
or untrappable (`KILL`, by name or number) signal spec, an `EXIT` trap
firing exactly once and `trap_exit_fired` guarding a second fire on the same
`shell_state_t`, `trap - EXIT` resetting the slot, an `EXIT` trap that
doesn't itself call `exit` never overriding the run's real status versus one
that does overriding it (matching bash), `trap '' SIGSPEC` being "set but
does nothing" (distinct from never trapping), a real spawned `-c` process
actually reaching `shell_app_main()`'s own exit point for its `EXIT` trap,
`trap`'s bare-listing output format (`trap -- 'ACTION' SIGSPEC`), a live
`INT` signal at the idle prompt of a real interactive session running the
trapped action instead of the default "^C, fresh prompt" (confirmed via a
`shell_test_probe` call, not by scraping the session's raw output -- that's
mostly per-keystroke ANSI redraw noise, easily large enough to fill a fixed
capture buffer before the text of interest ever appears in it), and the same
live signal consulted from `shell_compound__loop_should_stop()` instead,
where an `INT` trap that calls `exit` is what finally ends a `while true`
loop that would otherwise never stop on its own.

`..._printf_case` covers `printf`: `%s`/`%d` basics, backslash-escape
decoding of FORMAT (`\t`, `\n`, `%%` as a literal `%` consuming no
ARGUMENT), width/flags (right-justify, left-justify, zero-pad) passed
through to the reconstructed sub-format, `%x`/`%X`/`%o` radix conversions,
`%c` printing just an ARGUMENT's first character (and nothing at all for an
empty one), `%b`'s additional backslash-decoding of its own ARGUMENT on top
of `%s`'s usual behavior, FORMAT recycling against leftover ARGUMENTs when
it has at least one argument-consuming conversion but never recycling with
none (extra ARGUMENTs then simply ignored), a missing ARGUMENT defaulting to
`""`/`0` instead of erroring, a missing FORMAT being a usage error (status
2, same convention `trap`'s own usage error uses), and an unrecognized
conversion character being a different, status-1 error (matching bash's own
distinction between the two). Every case redirects the builtin's output to a
real file and reads it back, reusing
`selftest__run_shell_builtin_redirect_case()`'s own pattern rather than any
session/child-process machinery, since printf's output has nothing
timing-sensitive about it; each expected string spells a printf-emitted
newline as `\r\n`, not `\n`, per the same ONLCR session-output convention
noted on `..._output_redirect_case`'s and `..._builtin_redirect_case`'s own
`expected[]` arrays.
