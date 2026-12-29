# String byte and Unicode escapes

Add lexer support for `\xNN` byte escapes and `\uNNNN` / `\u{H...}` Unicode
scalar escapes (UTF-8 encoded) in Nife string literals. Reject malformed hex,
truncated escapes, surrogate code points, values above `U+10FFFF`, and NUL with
existing `E0105`/`E0106` diagnostics. Positive coverage checks exact bytes for
ASCII hex, four-digit Unicode, braced Unicode, non-ASCII and 4-byte UTF-8;
compile-fail fixtures cover incomplete hex and surrogate rejection.
