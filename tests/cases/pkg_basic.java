/* 包声明：编译单元属于 demo 包，同单元的 Helper 按同包解析成 demo/Helper；
   catch 的 java.lang.ArrayIndexOutOfBoundsException 由隐式 java.lang 解析。 */
package demo;

class Helper {
    int twice(int x) {
        return x * 2;
    }
}

public class PkgBasic {
    public static void main(String[] args) {
        Helper h = new Helper();
        System.out.println(h.twice(21));
        try {
            int[] a = new int[1];
            System.out.println(a[2]);
        } catch (ArrayIndexOutOfBoundsException e) {
            System.out.println("boom");
        }
    }
}