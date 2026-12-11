/* 经 Bootstrap 加载 java/lang/Object，用户构造走真实 Object.<init> */
public class LoaderDelegateObject {
    int x;

    LoaderDelegateObject() {
        x = 1;
    }

    public static void main(String[] args) {
        LoaderDelegateObject o = new LoaderDelegateObject();
        System.out.println(o.x);
        System.out.println("ok");
    }
}
