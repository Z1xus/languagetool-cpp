# languagetool-cpp

Slopped languagetool cpp rewrite for my personal use with espanso (:fix expansion)

Linux only. I don't plan Windows support or anything else really, you can add it yourself. Only posting this repo for preservation.

## Install

Needs CMake 3.28+, Ninja, Git, pkg-config, GCC or Clang (C++23, LLD for Clang), wayland-client, wayland-protocols and wayland-scanner. CMake fetches PCRE2 and pugixml.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build build && cmake --install build
systemctl --user daemon-reload && systemctl --user enable --now languagetool.service
```

```yaml
# ~/.config/espanso/match/languagetool.yml
matches:
  - triggers: [":languagetool", ":fix"]
    replace: "{{corrected}}"
    vars:
      - name: corrected
        type: script
        params: { args: ["%HOME%/.local/bin/languagetool", "fix"], trim: false }
```

It also works from the terminal while the daemon is running:

```sh
echo "she dont likes it" | languagetool correct
languagetool check < notes.txt
```

## Limitations

- Only does American English, plain text, up to 4 MiB
- Always picks the first suggestion
- `:fix` only works within 10 seconds of selecting the text
- Doesn't use LanguageTool's n-gram data
- Your compositor has to support `ext-data-control-v1`

## Credits

We love [LanguageTool](https://github.com/languagetool-org/languagetool). All the rules and data here are the work of its devs and contributors, so go support them. Licensed under [LGPL-2.1](LICENSE), same as the original.
