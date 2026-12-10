public class RefCmp {
    public static void main(String[] args) {
        String s = null;
        System.out.println(s == null);
        System.out.println(s != null);
        System.out.println(null == null);
        System.out.println(null != null);

        RCBox a = new RCBox();
        RCBox b = a;
        RCBox c = new RCBox();
        System.out.println(a == b);
        System.out.println(a != c);
        System.out.println(a == c);

        if (s == null) {
            System.out.println(1);
        } else {
            System.out.println(0);
        }
        if (a != null) {
            System.out.println(2);
        }
    }
}

class RCBox {
}
