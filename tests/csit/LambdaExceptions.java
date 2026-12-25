interface IntOp { int apply(int x); }
class Adder { int base; Adder(int b){base=b;} int add(int x){ return base + x; } static int dbl(int x){ return x * 2; } }
class Res implements AutoCloseable { static int closed; public void close(){ closed++; } }
public class LambdaExceptions {
  static int runOp(IntOp op, int n){ int s=0; for(int i=0;i<n;i++) s += op.apply(i); return s; }
  static int excLoop(int n){
    int s = 0;
    Object[] arr = new String[2];
    for (int i = 0; i < n; i++) {
      try {
        if ((i & 3) == 0) { int z = 0; s += 10 / z; }
        else if ((i & 3) == 1) { arr[0] = (i & 8) == 0 ? "ok" : Integer.valueOf(i); s += 5; }
        else if ((i & 3) == 2) throw new IllegalStateException();
        else s++;
      } catch (ArithmeticException e) { s += 1; }
        catch (ArrayStoreException e) { s += 2; }
        catch (RuntimeException e) { s += 3; }
        finally { s += 0; }
    }
    return s;
  }
  static int syncWork(int n){
    Object lock = new Object();
    int s = 0;
    for (int i = 0; i < n; i++) { synchronized (lock) { s += i & 7; } }
    return s;
  }
  static int twrWork(int n){
    int s = 0;
    for (int i = 0; i < n; i++) {
      try (Res r = new Res()) { s += i % 5; }
    }
    return s + Res.closed;
  }
  public static void main(String[] a){
    Adder ad = new Adder(10);
    IntOp mul = x -> x * 3;
    IntOp add = ad::add;
    IntOp dbl = Adder::dbl;
    System.out.println(runOp(mul, 1000) + runOp(add, 1000) + runOp(dbl, 1000));
    System.out.println(excLoop(400));
    System.out.println(syncWork(500));
    System.out.println(twrWork(200));
  }
}
