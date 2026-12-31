The library sources build under Clang with no warning.
The size walks keep `optimize("Os")` under GCC only, and a `clang_warnings` test checks the sources with `clang -Wall -Wextra -Werror` on a machine with Clang.
