public class Bench {
  static long work(int n) {
    long a = 1, b = 2, c = 3;
    for (int i = 0; i < n; i++) {
      int k = i & 255;
      a = a * 31 + (k ^ i) - (a >> 5);
      b = b + (a & 0xffff) * (k + 1) - (b >>> 3);
      c = (c ^ (a + b)) + (long)i * k;
      if ((i & 7) == 0) c -= b >>> 2; else c += a & 7;
    }
    return a + b + c;
  }
  public static void main(String[] x) { System.out.println(work(8000000)); }
}
