import static java.util.Collections.emptyList;
import static java.util.Collections.*;
import java.util.*;

@Deprecated
public sealed class P1Syntax<T extends Number & Comparable<T>> permits P1Syntax.Sub {
    @interface Ann {
        String value() default "x";
        int[] nums() default { 1, 2 };
        Class<?> type() default String.class;
    }

    interface I {
        default int m() { return 1; }
        static int s() { return 2; }
    }

    record Pair(int a, String b) {
        Pair {
            if (a < 0) throw new IllegalArgumentException();
        }
    }

    enum E {
        A(1) { int v() { return 1; } },
        B(2);
        final int x;
        E(int x) { this.x = x; }
        int v() { return x; }
    }

    static final class Sub extends P1Syntax<Integer> {
        Sub() { super(); }
    }

    class Inner { int x = 1; }

    @Ann(value = "t", nums = { 3, 4 })
    private Object field = new Object() { int z = 1; };
    private int[] ints = { 1, 2, 3 };
    private final Inner inner = new Inner();

    int test(Object obj, Sub sub) {
        class Local { int q() { return 1; } }
        Outer outer = new Outer();
        outer.new Inner2();
        int x = switch (obj.hashCode()) {
            case 0, 1 -> 10;
            case 2 -> { yield 20; }
            default -> 30;
        };
        if (obj instanceof String s && s.length() > 0) x += s.length();
        Runnable r = new Runnable() { public void run() {} };
        java.util.function.Function<String, Integer> f = String::length;
        java.util.function.Supplier<String[]> g = String[]::new;
        java.util.function.IntFunction<String[]> h = Class<?>[]::new;
        String text = """
                hello
                world
                """;
        while ((x = x - 1) > 0) { }
        return x + new Local().q() + text.length() + this.field.hashCode() + r.hashCode() + f.apply("a") + g.get().length + h.apply(0).length;
    }

    static class Outer {
        class Inner2 {}
    }
}