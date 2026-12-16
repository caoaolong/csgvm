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

        AMemberBox e = new AMemberBox("va", 1, 2, 3);
        System.out.println(e.n);
        System.out.println(e.text);

        AMemberBox f = new AMemberBox("super-va", 1);
        System.out.println(f.inherited);
        System.out.println(f.text);

        AIDefaultImpl ai = new AIDefaultImpl();
        System.out.println(ai.greet());
        System.out.println(AIDefaultApi.kind());
        System.out.println(new AIDefaultCaller().viaSuper());
    }
}

class AIDefaultCaller implements AIDefaultApi {
    String viaSuper() {
        return AIDefaultApi.super.greet();
    }
}
