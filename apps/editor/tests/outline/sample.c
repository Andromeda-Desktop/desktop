#include <stdio.h>

typedef struct {
  int x;
} Point;

struct node { struct node *next; };

int add(int a, int b);
char *name(void);

static int add(int a, int b) { return a + b; }

int
main(void)
{
  int local(int);
  return 0;
}
