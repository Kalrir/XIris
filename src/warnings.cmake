# The compiler's warnings that fail the build: each names a mistake, not a style. A list by number, not all of them, so a new
# compiler with new warnings cannot stop the build.
#   C4700 C4701 C4703  a value read before it is set        C4715  a path that returns nothing
#   C4172  the address of a local returned                  C4293  a shift by more bits than there are
#   C4805  bool mixed with a number                         C4838  a narrowing conversion in { }
if(MSVC)
  add_compile_options(/we4700 /we4701 /we4703 /we4715 /we4172 /we4293 /we4805 /we4838)
endif()
