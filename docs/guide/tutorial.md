# Your first EigenScript program

## Build and run

With Git, Make and a C compiler installed, run
`git clone https://github.com/InauguralSystems/EigenScript.git`, then
`cd EigenScript` and `make`. The release interpreter is
`build/release/eigenscript`. You can also use the [playground](../playground/).

Save this as `hello.eigs` and run `build/release/eigenscript hello.eigs`.
The word `is` binds a value. Read `print of` as a call to print that value.

```eigenscript
greeting is "Hello, EigenScript!"
print of greeting
```
```output
Hello, EigenScript!
```

## Ask what changed

Replace the file with a running total. Before running it, predict what
the second line of output will contain.

```eigenscript
total is 5
total is total + 3
print of total
print of (prev of total)
```
```output
8
5
```

The observer remembers assignments to a name. Here `prev of total`
reads the value just before the addition. Add another assignment before
the print calls and run again. The previous value will now be 8.
For longer histories see [temporal interrogatives](../reference/SPEC.md#temporal-interrogatives).

## Compare two Fibonacci algorithms

Run `build/release/eigenscript examples/fibonacci.eigs`. The first function
breaks each problem down into two smaller calls. The second carries only
the last two terms. Both receive their argument through the implicit name
`n`. Check the recursive answer against item 10 of the list, counting from zero.

```eigenscript
# Fibonacci — recursive and iterative
# Demonstrates: functions, recursion, loops, lists

# Recursive
define fib_rec as:
    if n <= 1:
        return n
    return (fib_rec of (n - 1)) + (fib_rec of (n - 2))

print of ("fib(10) recursive: " + (str of (fib_rec of 10)))

# Iterative
define fib_iter as:
    if n <= 1:
        return n
    a is 0
    b is 1
    for i in range of [2, n + 1]:
        temp is a + b
        a is b
        b is temp
    return b

# Print first 15 fibonacci numbers
result is []
for i in range of 15:
    append of [result, fib_iter of i]
print of ("First 15: " + (str of result))

```
```output
fib(10) recursive: 55
First 15: [0, 1, 1, 2, 3, 5, 8, 13, 21, 34, 55, 89, 144, 233, 377]
```
