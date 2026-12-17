import java.util.Iterator;

public class GenericIterable {
    static class PairIt<T> implements Iterator<T> {
        T a;
        T b;
        int state;
        PairIt(T a, T b) { this.a = a; this.b = b; this.state = 0; }
        public boolean hasNext() { return state < 2; }
        public T next() {
            T r = state == 0 ? a : b;
            state = state + 1;
            return r;
        }
    }
    static class PairList<T> implements Iterable<T> {
        T a;
        T b;
        PairList(T a, T b) { this.a = a; this.b = b; }
        public Iterator<T> iterator() { return new PairIt<T>(a, b); }
    }
    static void show(PairList<? extends Number> xs) {
        for (Number n : xs) System.out.println(n.intValue());
    }
    public static void main(String[] args) {
        PairList<Integer> ints = new PairList<Integer>(Integer.valueOf(3), Integer.valueOf(4));
        show(ints);
        for (Integer x : ints) System.out.println(x.intValue() + 10);
    }
}