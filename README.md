# The Abenojur Programming Language

Abenojur is a native, Windows-first programming language and toolchain with a readable syntax, a growing standard library, a package manager, FFI support, HTTP/web tooling, DLL exports, ownership-oriented safety checks, and a custom build pipeline.
Made by ChatGPT Codex 5.4 Reasoning.

The command-line tool is `aben`.

## Status

- Target: Windows x64
- Toolchain command: `aben`
- Language extension: `.abj`
- Runtime style: native executable build with Aben-owned runtime pieces
- Package manager: built into `aben get`

This repository contains the language source, the standard library, examples, package tooling, and learning material.

## Features

- Readable syntax with keywords like `task`, `hold`, `change`, `structure`, `choice`, `unsafe`, `meanwhile`, `launch`
- Native executable builds
- DLL builds with exported `share task`
- Package manager with project-local `.programdeps`
- Built-in HTTP client and HTTP server support
- Harbor micro-framework package and local example
- WinAPI and C FFI support
- Ownership and safety checks
- Async/task handles with `launch`, `task_wait`, and `await_*`
- Colorized output and `showsl` for same-line terminal prompts

## Quick Start

Build the toolchain:

```powershell
.\build.ps1
```

Check a program:

```powershell
.\build\aben.exe check .\examples\showcase.abj
```

Compile and run:

```powershell
.\build\aben.exe run .\examples\showcase.abj
```

Build a native executable:

```powershell
.\build\aben.exe build .\examples\showcase.abj .\build\showcase.exe
.\build\showcase.exe
```

## Hello World

```abj
task start {
    show "Hello, world!";
}
```

## Variables

```abj
task start {
    hold name = "Abenojur";
    hold count = 3;
    show name;
    show count;
}
```

Locked bindings are immutable and cannot be reassigned or consumed:

```abj
task start {
    hold locked version = "1.0";
    show version;
}
```

## Functions

```abj
task add takes left, right {
    give left + right;
}

task start {
    show add(7, 5);
}
```

## Structures

```abj
structure Person {
    name;
    age;
}

task start {
    hold person = make Person {
        name = "Maya",
        age = 24
    };

    show person.name;
    change person.age = person.age + 1;
    show person.age;
}
```

## Choices

```abj
choice Mode {
    quiet,
    normal,
    verbose
}

task start {
    hold current = Mode.verbose;
    show current;
}
```

## Input And Output

```abj
import "./standabenoj/system/io.abj";

task start {
    showsl "cyan/$Name$/cyan white/$: $/white";
    hold name = read_line_trimmed();
    show "Hello, " + name;
}
```

## Async And Concurrency

```abj
import "./standabenoj/prelude.abj";

task work takes left, right {
    wait_ms(20);
    give left + right;
}

task start {
    hold job = launch work(7, 5);
    show task_wait(job, 100);
    show await_number(job);
}
```

Fire-and-forget is also available:

```abj
task log_later {
    wait_ms(20);
    show "background done";
}

task start {
    meanwhile log_later();
    show "foreground";
    wait_ms(60);
}
```

## FFI

```abj
extern library user32_native from "user32.dll";
extern task MessageBoxA takes hwnd, text, title, kind returns number from user32_native bind "MessageBoxA";

task start {
    unsafe {
        show MessageBoxA(0, text_ptr("Hello"), text_ptr("Abenojur"), 0);
    }
}
```

## DLL Export

```abj
share task add takes number left, number right returns number {
    give left + right;
}
```

Build it:

```powershell
.\build\aben.exe dll .\library.abj .\build\library.dll
```

## Package Manager

Packages install into `.programdeps`.

Install a package:

```powershell
.\build\aben.exe get harborweb
.\build\aben.exe get stdcore
```

Then import it:

```abj
import "harbor/harbor.abj";
import "stdcore/prelude.abj";
```

Registry:

- Package repository: https://github.com/Aquisorium/AbenojurLang-PackageRepo
- Raw registry index: https://raw.githubusercontent.com/Aquisorium/AbenojurLang-PackageRepo/main/repolist.json

## Project Config

If `abenconfig.aben` exists, `aben check`, `aben run`, and `aben build` can use it automatically.

Example:

```text
<compilemainfile>
'main.abj'

<binname>
'myapp'

<type>
'exe'

<deps>
harborweb
stdcore && latest
winbridge && v=1-0-0
```

## Repository Layout

- `src/` language frontend, backend, runtime, CLI
- `standabenoj/` standard library source
- `examples/` language examples, Harbor example, package-app example
- `tools/` packaging and maintenance scripts
- `learn/` documentation and the Aben Book

## Learning

Start here:

- [Aben Book](learn/Aben%20Book.md)

## Notes

- The current public target is Windows x64.
- The project is evolving toward more language-owned runtime and packaging.
- The package ecosystem is intentionally source-oriented, so packages stay readable and hackable.
