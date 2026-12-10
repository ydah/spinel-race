# Contributing

Pull requests are welcome.

- Run `make test` before you open one. CI runs it on `SPINEL_COMMIT`.
- A new sample in `test/race` comes with its `.race` file (the exit code and
  the reported places) and, when it needs one, an `.env` file.
- A change of `SPINEL_COMMIT` follows docs/development.md.
- Keep one topic in one pull request.
- Write code comments and documents in English, in short sentences.

Report a defect of spinel itself to [matz/spinel](https://github.com/matz/spinel),
with a program that shows it without these tools.
