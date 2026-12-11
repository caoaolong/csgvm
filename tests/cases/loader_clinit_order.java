/* 初始化顺序：超类 <clinit> 先于子类（字段初值进 clinit） */
class LoaderClinitParent {
    static int p = printP();

    static int printP() {
        System.out.println("P");
        return 7;
    }
}

public class LoaderClinitOrder extends LoaderClinitParent {
    static int c = printC();

    static int printC() {
        System.out.println("C");
        return p + 1;
    }

    public static void main(String[] args) {
        System.out.println(c);
    }
}
