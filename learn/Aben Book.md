# The Aben Book

## Introduction

Abenojur is a readable systems-and-app language built around straightforward keywords and a practical native toolchain.

The core idea is simple:

- code should be easy to read
- the toolchain should build native Windows programs
- low-level features should exist, but be explicit
- the language should be usable for command-line tools, apps, servers, libraries, and bindings

The tool command is `aben`.

## Your First Program

```abj
task start {
    show "Hello, world!";
}
```

Run it:

```powershell
.\build\aben.exe run .\hello.abj
```

## Basic Syntax

Programs are made of `task` declarations.

```abj
task greet {
    show "hello";
}
```

The entry point is normally:

```abj
task start {
    show "ready";
}
```

## Variables

Use `hold` to define a value:

```abj
task start {
    hold name = "Abenojur";
    hold count = 3;
    show name;
    show count;
}
```

Use `change` to update a value:

```abj
task start {
    hold count = 1;
    change count = count + 1;
    show count;
}
```

### Locked Variables

If a value must never change, use `hold locked`:

```abj
task start {
    hold locked version = "1.0";
    show version;
}
```

Locked values cannot be reassigned and cannot be consumed by ownership-moving operations.

## Text, Numbers, and Booleans

```abj
task start {
    hold title = "Aben";
    hold size = 12;
    hold ready = yes;

    show title;
    show size;
    show ready;
}
```

## Arrays

```abj
task start {
    hold values = [3, 7, 9];
    show values[0];
    show values[2];
}
```

## Functions

Tasks can accept values with `takes` and return with `give`.

```abj
task add takes left, right {
    give left + right;
}

task start {
    show add(7, 5);
}
```

## Control Flow

### If

```abj
task start {
    hold value = 10;
    if value > 5 {
        show "large";
    } otherwise {
        show "small";
    }
}
```

### While

```abj
task start {
    hold count = 3;
    loop while count > 0 {
        show count;
        change count = count - 1;
    }
}
```

### Counted Loop

```abj
task start {
    loop times 3 {
        show "tick";
    }
}
```

### Break and Continue

```abj
task start {
    hold value = 0;
    loop while value < 6 {
        change value = value + 1;
        if value == 2 {
            continue;
        }
        if value == 5 {
            break;
        }
        show value;
    }
}
```

## Structures

Use `structure` for grouped data:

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

Use `choice` for named states:

```abj
choice Mode {
    quiet,
    normal,
    verbose
}

task start {
    hold current = Mode.normal;
    show current;
}
```

## Imports

Relative imports:

```abj
import "./helpers.abj";
```

Package imports:

```abj
import "harbor/harbor.abj";
import "stdcore/prelude.abj";
```

## The Standard Library

The standard library lives in `standabenoj/`.

Useful areas:

- `core/` math, text helpers, prelude, path helpers
- `system/` IO, time, process, memory, crypto, WinAPI
- `net/` HTTP, webserver, websocket, Harbor
- `ffi/` C FFI and Windows bindings

## Input and Output

Use `show` to print a line:

```abj
task start {
    show "Hello";
}
```

Use `showsl` to print without adding a new line:

```abj
task start {
    showsl "Info: ";
}
```

### Colors

Text output supports inline color markers:

```abj
task start {
    show "red/$Error$/red white/$ happened$/white";
}
```

## Files and Directories

```abj
import "./standabenoj/system/fs.abj";

task start {
    show current_path();
    show exists("note.txt");
}
```

## HTTP and Web

HTTP client example:

```abj
import "./standabenoj/net/http.abj";

task start {
    hold body = get_text("https://example.com");
    show last_http_status();
    show body;
}
```

Simple Harbor server:

```abj
import "harbor/harbor.abj";

task start {
    hold root = harbor_site_root();
    hold server = harbor_http_local(8088);

    loop while harbor_next(server) {
        if harbor_try_builtin_routes_plain(server, root) {
            continue;
        }

        if harbor_route_get("/api") {
            harbor_reply_api_info_plain(server, "My App", 8088);
            continue;
        }

        harbor_not_found_plain(server);
    }
}
```

## Concurrency

### meanwhile

Use `meanwhile` for fire-and-forget work:

```abj
task worker {
    wait_ms(20);
    show "done";
}

task start {
    meanwhile worker();
    show "front";
    wait_ms(60);
}
```

### launch and await

Use `launch` when you want a task handle and a result:

```abj
task add_later takes left, right {
    wait_ms(20);
    give left + right;
}

task start {
    hold job = launch add_later(7, 5);
    show task_wait(job, 100);
    show await_number(job);
}
```

## Memory and Safety

Abenojur has a safety layer for ownership-sensitive operations.

Unsafe operations must be explicit:

```abj
task start {
    unsafe {
        hold ptr = memory_alloc(16);
        memory_free(ptr);
    }
}
```

The checker catches issues such as:

- use after free
- double free
- unsafe operation outside `unsafe`
- invalid owner transfer
- locked variable consumption

## FFI

You can bind DLL functions:

```abj
extern library kernel32_native from "kernel32.dll";
extern task Kernel32Sleep takes number amount returns void from kernel32_native bind "Sleep";

task start {
    unsafe {
        Kernel32Sleep(100);
    }
}
```

## DLL Libraries

Use `share task` to export a function:

```abj
share task add takes number left, number right returns number {
    give left + right;
}
```

Build:

```powershell
.\build\aben.exe dll .\library.abj .\build\library.dll
```

## Package Manager

Install a package:

```powershell
.\build\aben.exe get harborweb
.\build\aben.exe get stdcore
```

Packages install into `.programdeps/`.

The project can then import by alias:

```abj
import "harbor/harbor.abj";
import "stdcore/prelude.abj";
```

## Project Configuration

You can use `abenconfig.aben` to define the main file, output name, build type, and dependencies.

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
```

## Advanced Topics

### WinAPI

The language can call into Windows APIs using declarative extern bindings and helper wrappers.

### Web Servers

Harbor and the native web runtime make it possible to serve files, JSON, and simple APIs.

### Native Libraries

Abenojur can export DLLs and consume them back through its FFI layer.

### Native Build Pipeline

The language emits native build artifacts and continues moving toward a more language-owned toolchain.

## Practical Advice

- Keep safe code safe by default.
- Use `unsafe` only around the smallest low-level block you need.
- Prefer source packages and readable imports.
- Use `abenconfig.aben` for projects with dependencies.
- Use Harbor for quick web apps and APIs.

## Where To Go Next

- Read the examples directory
- Install packages with `aben get`
- Explore `standabenoj/`
- Build a CLI tool, DLL, or web server
