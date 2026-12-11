public class RefArray2 {
    public static void main(String[] args) {
        RaBox[][] g = new RaBox[2][2];
        g[0][0] = new RaBox(1);
        g[1][1] = new RaBox(2);
        System.out.println(g[0][0].v);
        System.out.println(g[1][1].v);

        Object[][] oo = new Object[1][];
        oo[0] = new Object[2];
        oo[0][0] = "a";
        System.out.println((String) oo[0][0]);

        RaBox[][] jagged = new RaBox[2][];
        jagged[0] = new RaBox[1];
        jagged[0][0] = new RaBox(9);
        System.out.println(jagged[0][0].v);
    }
}

class RaBox {
    int v;
    RaBox(int x) { this.v = x; }
}
