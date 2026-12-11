class SmokeVirtual {
    public static void main(String[] args) {
        SmokeShape a = new SmokeCircle();
        SmokeShape b = new SmokeSquare();
        System.out.println(a.name());
        System.out.println(b.name());
        System.out.println(a.describe());
        System.out.println(b.describe());
    }
}

class SmokeShape {
    public String name() { return "Shape"; }
    public String describe() { return "a " + name(); }
}

class SmokeCircle extends SmokeShape {
    public String name() { return "Circle"; }
}

class SmokeSquare extends SmokeShape {
    public String name() { return "Square"; }
}
