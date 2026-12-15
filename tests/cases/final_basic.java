/* T8：final 局部变量、static final 常量、构造器里一次赋值的 blank final
   都应正常编译运行；class 文件里字段带 ACC_FINAL（javap 可核）。 */
class FinalBasic {
    static final int K = 7;
    final int withInit = 2;
    final int blank;

    FinalBasic() {
        blank = 3;
    }

    public static void main(String[] args) {
        final int x = 5;
        System.out.println(x);

        FinalBasic o = new FinalBasic();
        System.out.println(o.withInit);
        System.out.println(o.blank);
        System.out.println(K);
    }
}