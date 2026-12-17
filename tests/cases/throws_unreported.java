class ThRowE extends Exception { }

public class throws_unreported {
    static void f() throws ThRowE {
        throw new ThRowE();
    }
    public static void main(String[] args) {
        f();
    }
}