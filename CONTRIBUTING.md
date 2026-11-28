# Contributing to TrenchBroom MCP

TrenchBroom MCP is a fork of [TrenchBroom] that adds an MCP server for AI agents. Where
to go depends on what your report or change is about:

- **The MCP server, or anything that only happens in TrenchBroom MCP:** use
  [this fork's issues].
- **Anything that also happens in TrenchBroom itself:** check it with an official
  TrenchBroom build, then report it at the [TrenchBroom issue tracker]. TrenchBroom's
  developers don't support this fork, so please don't send them problems with it.
- **Code changes to the editor that aren't about the MCP server** belong in TrenchBroom;
  this fork takes them from there.

Bug reports and suggestions for the MCP server are welcome. If you want to contribute
code, open an issue first so we can agree on the approach.

## Suggesting a Feature

If you have an idea for the MCP server, submit it at [this fork's issues]. Ideas for the
editor itself go to the [TrenchBroom issue tracker]. Try to describe your feature, but
don't go into too much detail. If it gets picked up, we will hash out the details
together.

## Reporting Bugs

Submit bug reports where the list above says. Be sure to include the following information:

- *Version*: the version and build from the About box, e.g. "Version 2026.2 Build f335082"
- *For MCP problems*: the agent and model you used, and the tool calls that went wrong if
  you have them
- *Operation system and version*: e.g. "Windows 7 64bit"
- *Crash report and the map file*: When TrenchBroom crashes, it saves a crash report and the map file automatically.
  These files are placed in the folder containing the current map file, or in your documents folder if the current map
  hasn't been saved yet. For example, if the map file you are editing has the name "rtz_q1.map", the crash report will
  be named "rtz_q1-crash.txt", and the saved map file will be named "rtz_q1-crash.map". Existing files are not
  overwritten - TrenchBroom creates new file names by attaching a number at the end. Please choose the files with the
  highest numbers when reporting a bug.
- *Exact steps to reproduce*: It is really helpful if you can provide exact info on how to reproduce the problem.
  Sometimes this can be difficult to describe, so you can attach screenshots or make screencasts if necessary. If you
  cannot reproduce the problem, please submit a bug report either way. The cause of the problem can often be deduced
  anyway.

## Submitting Pull Requests

Pull requests to this fork follow TrenchBroom's rules, so that its changes stay easy to
review and to keep in step with upstream. Please read them BEFORE starting your work.

- Before you start working on a pull request, file an issue or comment on an existing one
  so that we can agree on the approach. This significantly reduces churn and review
  effort later on.
- Before you make a pull request, please split up changes into individual commits where
  you add each change step by step. Don't touch code twice unnecessarily. Don't push
  commits to fix problems of your earlier commits. The history should be clean, as if you
  had perfectly planned it and executed the plan
  - This makes pull requests much easier to review, and also makes it easier to judge whether there are tests missing.
  - Each individual commit should compile without errors, test green and the editor should
    be working correctly. Think about it as a series of small transformations that take
    the code from the before state to the goal state, with each step being correct and
    testable.
  - Don't merge the master branch into your PR. Rebase your branch onto master instead.
- Add unit tests wherever possible, even if tests are missing. Add tests for existing code
  for bonus points.
- For changes to the MCP server, run its tests in `lib/TbUiLib/test/mcp` (see the README
  there) and add to them.
- Format your changes with clang-format 18, the version CI checks with; newer versions
  lay out some code differently.
- Please respond timely to review comments, even if you did not receive feedback in a
  timely fashion.
- If there are changes requested in the pull request, please create individual fixup
  commits for the changes so that they get squashed into the correct commits. That keeps
  the history nice and clean, instead of putting one larger cleanup commit on top.

[TrenchBroom]: https://github.com/TrenchBroom/TrenchBroom
[TrenchBroom issue tracker]: https://github.com/TrenchBroom/TrenchBroom/issues/
[this fork's issues]: https://github.com/graphnode/TrenchBroom-MCP/issues/

## AI-Assisted Contributions

The use of AI-assisted development tools is permitted. Contributors remain solely
responsible for all submitted code, including code generated or modified with AI
assistance.

By submitting a contribution, you assert that:
- you have reviewed and understood the contribution,
- you are capable of explaining how it works,
- your contribution complies with TrenchBroom's license requirements, which this fork
  shares,
- your contribution does not knowingly incorporate incompatible third-party code,
- you accept responsibility for defects, security issues, and licensing problems in the
  submitted code.

Please do not submit code that you do not understand.