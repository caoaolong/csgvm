interface Greeter { String greet(String n); default String hi(String n) { return "hi " + n; } }
class Loud implements Greeter { public String greet(String n) { return "HELLO " + n.toUpperCase(); } }
class Node { int v; Node next; Node(int v, Node n){this.v=v;this.next=n;} }
public class HotLoops {
  static int strWork(int n){
    String s = "abcdef";
    int acc = 0;
    for (int i = 0; i < n; i++) {
      String t = s.substring(i % 3, 4);
      if (t.indexOf('c') >= 0) acc += t.length();
      else acc -= t.concat("x").charAt(0);
      if (s.equals("abcdef")) acc += s.hashCode() & 7;
      if (s.startsWith("abc")) acc++;
      acc += s.compareTo("abcd") > 0 ? 1 : 2;
    }
    return acc;
  }
  static long arrWork(int n){
    byte[] b = new byte[16]; short[] sh = new short[16]; char[] ch = new char[16];
    long[] l = new long[16]; float[] f = new float[16]; double[] d = new double[16]; boolean[] z = new boolean[16];
    for (int i = 0; i < 16; i++) { b[i]=(byte)(i*7); sh[i]=(short)(i*-300); ch[i]=(char)(65+i); l[i]=(long)i*i*1000003L; f[i]=i*0.5f; d[i]=i*0.25; z[i]=(i&1)==0; }
    long s = 0;
    for (int k = 0; k < n; k++) {
      int i = k & 15;
      b[i] += 1; sh[i] ^= 3; ch[i]++; l[i] += i; f[i] += 0.5f; d[i] *= 1.0; z[i] = !z[i];
      s += b[i] + sh[i] + ch[i] + l[i] + (long)(f[i]*2) + (long)(d[i]*4) + (z[i]?1:0);
    }
    return s;
  }
  static int multi(int n){
    int[][][] a = new int[4][5][6];
    int s = 0;
    for (int k = 0; k < n; k++) {
      int i = k & 3, j = (k >> 2) % 5, q = k % 6;
      a[i][j][q] = a[i][j][q] + k;
      s += a[i][j][q] & 255;
    }
    return s;
  }
  static int listWork(int n){
    Node head = null;
    for (int i = 0; i < 40; i++) head = new Node(i, head);
    int s = 0;
    for (int k = 0; k < n; k++) {
      for (Node p = head; p != null; p = p.next) { p.v += 1; s ^= p.v; }
    }
    return s;
  }
  static String strSwitch(String s){
    switch (s) { case "one": return "1"; case "two": return "2"; case "three": return "3"; default: return "?"; }
  }
  public static void main(String[] args){
    int s = 0;
    for (int i = 0; i < 300; i++) s += strWork(i % 20);
    System.out.println(s);
    System.out.println(arrWork(1000));
    System.out.println(multi(500));
    System.out.println(listWork(60));
    Greeter g = new Loud();
    for (int i = 0; i < 100; i++) { if (i == 99) System.out.println(g.greet("bob") + " / " + g.hi("x")); }
    String[] keys = {"one","two","three","four"};
    int sw = 0; for (int i = 0; i < 100; i++) sw += strSwitch(keys[i & 3]).charAt(0);
    System.out.println(sw);
    Object o = new int[2][3];
    System.out.println(o instanceof int[][]);
    System.out.println(o instanceof Cloneable);
    int[] aa = {5,4,3,2,1};
    int inv = 0; for (int i = 0; i < aa.length; i++) for (int j = i+1; j < aa.length; j++) if (aa[i] > aa[j]) { int t=aa[i]; aa[i]=aa[j]; aa[j]=t; inv++; }
    System.out.println(inv + ":" + aa[0] + aa[4]);
  }
}
