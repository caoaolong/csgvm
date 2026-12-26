/* 纯循环基线：与 CallBenchS 相同的迭代次数与 long 运算，但不含任何方法调用。
   用于分离「循环本体 + 每迭代一次调度层往返」与「调用开销」。 */
public class LoopBench {
    public static void main(String[] a) {
        long sum = 0;
        for (int i = 0; i < 20000000; i++) {
            sum += (long) i * 31L + 7L;
        }
        System.out.println(sum);
    }
}
