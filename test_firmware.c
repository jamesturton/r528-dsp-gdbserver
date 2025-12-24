/*
 * test_firmware.c - Simple test firmware for R528 HiFi4 DSP
 * 
 * This provides a minimal firmware for testing the GDB server.
 * It demonstrates breakpoints, watchpoints, and basic DSP operation.
 */

/* Volatile to prevent optimization and allow watchpoint testing */
volatile int counter = 0;
volatile int test_var = 0;
volatile int result = 0;

/* Simple delay loop */
void delay(int count)
{
    volatile int i;
    for (i = 0; i < count; i++) {
        /* Spin */
    }
}

/* Test function for breakpoint testing */
int add_numbers(int a, int b)
{
    return a + b;
}

/* Test function with loop */
int sum_to_n(int n)
{
    int sum = 0;
    for (int i = 1; i <= n; i++) {
        sum += i;
    }
    return sum;
}

/* Test watchpoint by writing to variable */
void test_watchpoint(void)
{
    test_var = 0;
    delay(100);
    test_var = 42;      /* Watchpoint should trigger here */
    delay(100);
    test_var = 100;     /* And here */
}

/* Main function */
int main(void)
{
    /* Initialize */
    counter = 0;
    result = 0;
    
    /* Test basic arithmetic - good breakpoint target */
    result = add_numbers(10, 20);
    
    /* Test loop - good for stepping */
    result = sum_to_n(10);
    
    /* Test watchpoint trigger */
    test_watchpoint();
    
    /* Main loop */
    while (1) {
        counter++;
        delay(1000);
        
        /* Toggle result periodically */
        if (counter % 10 == 0) {
            result = ~result;
        }
        
        /* Breakpoint opportunity */
        if (counter == 100) {
            counter = 0;    /* Set breakpoint here to catch wrap */
        }
    }
    
    return 0;
}

/*
 * Debugging suggestions:
 *
 * 1. Set breakpoint on main:
 *    (gdb) break main
 *    (gdb) continue
 *
 * 2. Set breakpoint on add_numbers:
 *    (gdb) break add_numbers
 *    (gdb) continue
 *    (gdb) print a
 *    (gdb) print b
 *    (gdb) finish
 *    (gdb) print $a2   # Return value
 *
 * 3. Set watchpoint on test_var:
 *    (gdb) watch test_var
 *    (gdb) continue
 *    # Will stop when test_var is written
 *
 * 4. Single-step through sum_to_n:
 *    (gdb) break sum_to_n
 *    (gdb) continue
 *    (gdb) stepi
 *    (gdb) info registers
 *
 * 5. Monitor counter in main loop:
 *    (gdb) watch counter
 *    (gdb) continue
 *    # Or set conditional breakpoint:
 *    (gdb) break main.c:75 if counter == 50
 */
