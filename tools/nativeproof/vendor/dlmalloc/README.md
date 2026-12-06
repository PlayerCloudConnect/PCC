# dlmalloc 2.8.6

`malloc.c` is Doug Lea's malloc, taken unmodified from the author's own
distribution point:

    https://gee.cs.oswego.edu/pub/misc/malloc.c
    sha256 be7be56b40b4b31417e74e77687f9b96127ea6cae534cf236aee40a4c739508d
    6291 lines, version 2.8.6, re-licensed MIT-0 on 25 September 2023

Not modified. Every choice PCC makes about it is a macro defined in
`../../pcc_heap.c` before that file is included, which is the configuration
method the source itself documents.

## Why this and not something written here

PCC needs a general-purpose allocator for ffmpeg's frame buffers, chiaki's
queues, curl and OpenSSL's small churn and SDL's framebuffers, all from
several threads at once. That is the allocator the whole app's stability rests
on, and hand-rolling one to sit under 43 MB of streaming code is not a trade
worth making when a twenty-year-proven one configures cleanly onto a custom
backing store.
