interface ExtCtorMaker {
    AMemberBox make(int n, String text);
}

public class CallExtCtorRef {
    public static void main(String[] args) {
        ExtCtorMaker maker = AMemberBox::new;
        AMemberBox box = maker.make(19, "ctor-ref");
        System.out.println(box.n);
        System.out.println(box.text);
    }
}
