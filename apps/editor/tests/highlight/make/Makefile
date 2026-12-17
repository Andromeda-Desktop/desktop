# Build the app
# <- @comment
CC := gcc
# <- @constant.builtin
#  ^^ @operator
#     ^^^ @string
NAME = app
# <- @constant !@constant.builtin
OBJS = $(patsubst %.c,%.o,$(wildcard src/*.c)) ${EXTRA}
# <- @constant
#      ^ @punctuation.special
#       ^ @punctuation.bracket
#        ^^^^^^^^ @function.builtin
#                           ^^^^^^^^ @function.builtin
#                                               ^ @punctuation.bracket
#                                                ^^^^^ @constant
#                                                     ^ @punctuation.bracket
ifeq ($(DEBUG),1)
# <- @keyword
#       ^^^^^ @constant
CFLAGS += -g
# <- @constant.builtin
#      ^^ @operator
else
# <- @keyword
CFLAGS += -DNDEBUG
endif
# <- @keyword
.PHONY: all clean
# <- @function.builtin
#     ^ @punctuation.delimiter
all: app
# <- @function
app: $(OBJS) | build
# <- @function
#      ^^^^ @constant
#            ^ @punctuation.delimiter
	@echo "linking $@"
#^ @operator
#               ^^ @variable.builtin
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS) && echo done $(@D)
#  ^^ @constant.builtin
#        ^^^^^^ @constant.builtin
#                      ^^ @variable.builtin
#                           ^^^^^^^ @constant.builtin
#                                                 ^^^^^ @variable.builtin
	-rm -f $<
#^ @operator
#       ^^ @variable.builtin
%.o: %.c
# <- @string.special
#    ^^^ @string.special
	$(CC) -c $< -o $@
define HELP
# <- @keyword
#      ^^^^ @constant
usage: make
# <- @string
endef
# <- @keyword
include config.mk
# <- @keyword
-include $(DEPS)
# <- @keyword
#          ^^^^ @constant
export CC
# <- @keyword
VERSION != git describe
#       ^^ @operator
FILES := $(shell ls *.c)
#          ^^^^^ @function.builtin
$(info built $(words $(OBJS)) objects)
# ^^^^ @function.builtin
#              ^^^^^ @function.builtin
SRC = $(OBJS:.o=.c)
#       ^^^^ @constant
#            ^^ @string
