/* Prepare 为静态槽填默认值；无显式初始化器时保持 0 / null */
public class LoaderStaticDefault {
    static int n;
    static String s;

    public static void main(String[] args) {
        System.out.println(n);
        System.out.println(s == null);
    }
}
