These are the sources of Haiku's ProcessController (src/apps/processcontroller of the Haiku tree, MIT licence, copyright
Haiku, Inc. and the authors named in each file), unchanged. hDesktop's Makefile builds them on 32-bit Haiku with the compiler
hDesktop itself is built with (gcc 13), because the system's ProcessController is built with gcc 2 there and cannot be loaded
into a gcc 13 program.
