#!/usr/bin/env python3
"""Write a header of the editor's tree-sitter queries.

gen-queries.py OUT --lang NAME --highlights FILE... [--injections FILE...] [--outline FILE...] [--lang ...]
Each kind's files join in the order given (a base language's file first)."""
import sys

DELIMITER = "tsq"


def main(argv):
    out, args = argv[1], argv[2:]
    languages = []
    kind = None
    for arg in args:
        if arg == "--lang":
            languages.append({"name": None, "highlights": [], "injections": [], "outline": []})
            kind = "name"
        elif arg in ("--highlights", "--injections", "--outline"):
            kind = arg[2:]
        elif kind == "name":
            languages[-1]["name"] = arg
        else:
            languages[-1][kind].append(arg)
    lines = ["#pragma once", "", "#include <string_view>", "", "namespace editor::queries {",
             "  struct Queries { std::string_view language, highlights, injections, outline; };",
             "  inline constexpr Queries queries[] = {"]
    for language in languages:
        texts = []
        for kind in ("highlights", "injections", "outline"):
            source = "".join(open(path, encoding="utf-8").read() + "\n" for path in language[kind])
            if f'){DELIMITER}"' in source:
                sys.exit(f"{language['name']}: query text contains the raw-string delimiter")
            texts.append(f'R"{DELIMITER}({source}){DELIMITER}"')
        lines.append(f'    {{"{language["name"]}", {", ".join(texts)}}},')
    lines += ["  };", "}", ""]
    with open(out, "w", encoding="utf-8") as handle:
        handle.write("\n".join(lines))


if __name__ == "__main__":
    main(sys.argv)
