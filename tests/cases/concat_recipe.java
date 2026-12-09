public class ConcatRecipe {
    public static void main(String[] args) {
        String s = "ab";
        /* 字面量里带 \u0001（拼接参数的占位符）：javac 会把它挪进
           BootstrapMethods 的常量参数，recipe 里改用 \u0002 指代 */
        System.out.println(s + "x\u0001y" + s);
        System.out.println(s + "|" + s);
    }
}
