class RetBase {
    Object value() {
        return null;
    }
}

class RetBad extends RetBase {
    int value() {
        return 1;
    }
}

public class OverrideRetBad {
    public static void main(String[] args) {
        System.out.println(1);
    }
}
