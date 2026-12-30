
STD := gnu2x
FLAGS := -Wall -Wextra -fsanitize=address,undefined

all: clean test

clean:
	@ rm -f a.out

test:
	gcc -std=${STD} ${FLAGS} test.c
