# Mini Language for VS Code

Syntax highlighting for the [Mini programming language](https://github.com/bareca/mini) (`.mini` files).

- Colors for keywords, types, functions, strings (with escape checking), numbers and `/* */` comments
- Bracket matching, auto-closing pairs and `/* */` block-comment toggling (Ctrl+/)
- Auto-indent after `if`/`elif`/`else` and function headers
- 4-space indentation enforced for `.mini` files (Mini rejects tabs)
- `#!/usr/bin/env mini` scripts are detected without the extension

## Install

```sh
code --install-extension mini-lang-0.1.0.vsix
```
(run it inside WSL if you use the WSL remote, so it is installed on the WSL side), then reload VS Code.
