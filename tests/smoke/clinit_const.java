/* 双轨：csgc 无 ConstantValue；javac 可能有。运行期读字段均应得到 7 */
class SmokeClinitConst {
    static final int X = 7;

    public static void main(String[] args) {
        System.out.println(SmokeClinitConst.X);
    }
}
