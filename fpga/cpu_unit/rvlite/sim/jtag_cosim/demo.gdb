# Each step prints a line "CHECK <name> <ok>", with 1 for ok. run.sh counts them.
set pagination off
set confirm off
set height 0
set remotetimeout 60
monitor reset halt
printf "CHECK reset-halt %d\n", $pc == 0
load
compare-sections
printf "CHECK entry %d\n", $pc == 0x100

# software breakpoint, in memory
break main
continue
printf "CHECK break-main %d\n", $pc >= (int)&main && $pc < (int)&main + 32
delete

# hardware breakpoint
hbreak print
continue
printf "CHECK hbreak %d\n", $pc == (int)&print && counter == 8 && s[0] == 'r'
printf "CHECK results %d\n", results[0] == 0 && results[1] == 1 && results[6] == 8 && results[7] == 13
printf "CHECK struct %d\n", item.nr == 42 && item.name[0] == 'a'
delete

# conditional breakpoint in a recursive function, and the call stack
break fib if n == 1 && (counter & 7) == 4
continue
backtrace
printf "CHECK recursion %d\n", n == 1
up
printf "CHECK caller %d\n", n == 2
delete

# watchpoint
watch counter
continue
continue
printf "CHECK watch %d\n", counter >= 9
delete

# steps
hbreak fib
continue
stepi
stepi
printf "CHECK stepi %d\n", $pc > (int)&fib && $pc < (int)&fib + 64
delete
finish
printf "CHECK finish %d\n", $pc >= (int)&main
next
next
step

# registers and memory
set $saved = $s3
set $s3 = 0x1234abcd
printf "CHECK register %d\n", $s3 == 0x1234abcd
set $s3 = $saved
set var item.nr = 43
set {char}0x4001 = 0x5A
set {short}0x4002 = 0x1357
printf "CHECK memory %d\n", item.nr == 43 && *(unsigned int *)0x4000 == 0x13575A00
printf "CHECK csr %d\n", $marchid == 0x13

# call a function in the target
printf "CHECK call %d\n", fib(10) == 55

# interrupt a running program
set $before = counter
monitor resume
monitor sleep 300
monitor halt
printf "CHECK run-halt %d\n", counter != $before
monitor reset run
monitor sleep 50
monitor halt
flushregs
printf "CHECK reset-run %d\n", $pc == 0
detach
quit
