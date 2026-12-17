public class main_overload {
    // JLS 12.1.4 defines only public static void main(String[]) as an entry
    // point. Same-named instance methods and overloads are ordinary methods;
    // javac accepts them and so must csgc. This case checks compilation only.
    main_overload main(main_overload self) { return self; }
    void main(int value) { }
    static void main() { }
}
