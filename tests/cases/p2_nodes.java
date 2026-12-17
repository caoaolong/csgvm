class P2Nodes {
    static int sf;
    int v;

    int ran(int x) { return x + 1; }

    static int add(int x) { return x + 2; }

    static int pick(int x) {
        return switch (x) {
            case 1 -> 10;
            case 2, 3 -> { yield 20; }
            default -> 30;
        };
    }

    static String name(int x) {
        String s = switch (x) {
            case 1 -> "one";
            case 2 -> "two";
            default -> "many";
        };
        return s;
    }

    static int sum(int[] a) {
        int total = 0;
        for (int v : new int[]{3, 4, 5}) {
            total += v;
        }
        return total;
    }

    public static void main(String[] args) {
        int a = 1;
        int b = (a = 5);
        System.out.println(a + b);
        a += 3;
        System.out.println(a);
        System.out.println(a = 9);
        int[] arr = {1, 2, 3};
        System.out.println(arr.length);
        System.out.println(arr[1]);
        int r = (arr[1] = 7);
        System.out.println(r + arr[1]);
        arr[2] += 4;
        System.out.println(arr[2]);
        int[] arr2 = new int[]{4, 5, 6};
        System.out.println(arr2[2]);
        byte[] bs = {1, 2};
        System.out.println(bs[1]);
        String[] ss = {"x", "y"};
        System.out.println(ss[0] + ss[1]);
        sf = 11;
        System.out.println(sf = 12);
        sf += 3;
        System.out.println(sf);
        P2Nodes p = new P2Nodes();
        p.v = 20;
        System.out.println(p.v = 21);
        p.v += 2;
        System.out.println(p.v);
        int[][] m = {{1, 2}, {3, 4}};
        m[1][0] = 8;
        System.out.println(m[0][1] + m[1][0]);
        System.out.println(add(a = 4));
        System.out.println(p.ran(p.v = 6));
        System.out.println(pick(1));
        System.out.println(pick(2));
        System.out.println(pick(9));
        System.out.println(name(1));
        System.out.println(name(2));
        System.out.println(name(7));
        System.out.println(sum(arr));
    }
}