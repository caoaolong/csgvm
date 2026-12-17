public class generic_bound_super {
    interface State { String label(); }

    static class Base<T> {
        T value;
        Base(T value) { this.value = value; }
        T get() { return value; }
    }

    // A class type variable with a non-Object bound used as the type argument
    // of a generic base. S must stay as TS; in the mapping instead of being
    // erased to Object.
    static class Change<S extends State> extends Base<S> {
        Change(S state) { super(state); }
        S getState() { return get(); }
    }

    static class Ready implements State {
        public String label() { return "ready"; }
    }

    public static void main(String[] args) {
        Change<Ready> c = new Change<Ready>(new Ready());
        System.out.println(c.getState().label());
    }
}
