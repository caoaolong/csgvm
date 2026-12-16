public class CallMember {
    public static void main(String[] args) {
        AMemberBox a = new AMemberBox();
        System.out.println(a.n);
        System.out.println(a.text);
        System.out.println(a.inherited);

        a.n = 40;
        a.text = "ok";
        a.n += 1;
        System.out.println(a.n);
        System.out.println(a.text);

        AMemberBox b = new AMemberBox(7);
        System.out.println(b.n);
        System.out.println(b.text);

        AMemberBox c = new AMemberBox(8, "xy");
        System.out.println(c.n + c.labelLength());
        System.out.println(c.text);

        AMemberBox.total = 2;
        System.out.println(AMemberBox.total);
        AMemberBox.total += 4;
        System.out.println(AMemberBox.total);

        AMemberBox d = new AMemberBox(20, "base", true);
        System.out.println(d.inherited);
        System.out.println(d.text);
        System.out.println(AMemberBox.scale(21));
        System.out.println(AMemberBox.scale("z"));
    }
}
