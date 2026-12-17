public class pattern_instanceof_generics {
    static class Box<T> {
        private T value;
        Box(T value) { this.value = value; }
        T get() { return value; }
    }

    static Object pick(Object source) {
        if (source instanceof String s) {
            return s;
        }
        Object o = null;
        if (o == null && source instanceof Box b) {
            return b.get();
        }
        if (!(source instanceof String d)) {
            return "not-text";
        } else {
            return d;
        }
    }

    public static void main(String[] args) {
        System.out.println(pick("hi"));
        Box<String> b = new Box<String>("s");
        System.out.println(pick(b));
        System.out.println(pick(new int[0]));
        System.out.println(b.get());
        System.out.println(Helper.twice(21));
    }
}

class Helper {
    static int twice(int x) { return x * 2; }
}