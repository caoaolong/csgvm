interface Shape { int area(); default int twice() { return area() * 2; } }
class Rect implements Shape { int w, h; Rect(int w,int h){this.w=w;this.h=h;} public int area(){ return w*h; } }
class Box { long lv; double dv; float fv; String s; Box next; }
class MyEx extends RuntimeException { int code; MyEx(int c){ code=c; } }
public class ArithOps {
  static int si; static long sl; static double sd; static float sf; static String ss;
  static int fidx;
  static int fact(int n){ return n<=1 ? 1 : n*fact(n-1); }
  static long fib(int n){ return n<2?n:fib(n-1)+fib(n-2); }
  static int sw(int x){ switch(x){case 0:return 10;case 1:return 11;case 2:return 12;case 5:return 15;default:return -1;} }
  static int lsw(int x){ switch(x){case 100:return 1;case 1000:return 2;case -500:return 3;case 7:return 4;default:return 0;} }
  static String sc(int x){ switch(x){case 1:return "a";case 2:return "b";default:return "z";} }
  static int arith(int a,int b,int c){
    int r = (a+b) * (c-a) - (b/c) + (b%c) + (a<<3) - (a>>2) + (a>>>1) + (a&b) + (a|b) + (a^b) + (-a);
    return r;
  }
  static long larith(long a,long b){
    long r = (a+b) * (b-a) + (a/b) + (a%b) + (a<<5) - (a>>3) + (a>>>2) + (a&b) + (a|b) + (a^b) + (-a);
    return r;
  }
  static int fcmp(float a,float b){ if(a<b) return 1; if(a<=b) return 2; if(a==b) return 3; if(a!=b) return 4; if(a>=b) return 5; if(a>b) return 6; return 7; }
  static int dcmp(double a,double b){ if(a<b) return 1; if(a<=b) return 2; if(a==b) return 3; if(a!=b) return 4; if(a>=b) return 5; if(a>b) return 6; return 7; }
  static int lcmp(long a,long b){ if(a<b) return 1; if(a<=b) return 2; if(a==b) return 3; if(a!=b) return 4; if(a>=b) return 5; if(a>b) return 6; return 7; }
  static void conversions(){
    int i=-1234567; long l=9876543210123L; float f=-3.75f; double d=2.9e18;
    System.out.println((long)i); System.out.println((float)i); System.out.println((double)i);
    System.out.println((int)l); System.out.println((float)l); System.out.println((double)l);
    System.out.println((int)f); System.out.println((long)f); System.out.println((double)f);
    System.out.println((int)d); System.out.println((long)d); System.out.println((float)d);
    int x=0x12345678; System.out.println((byte)x); System.out.println((char)x); System.out.println((short)x);
  }
  static void arrays(){
    byte[] ba={1,-2,127}; short[] sa={3,-4,32767}; char[] ca={65,66,65535}; int[] ia={10,20,30};
    long[] la={1L,-2L,1<<40}; float[] fa={1.5f,-2.5f}; double[] da={1.25,2.5}; boolean[] za={true,false,true};
    int[][] m={{1,2,3},{4,5,6}}; String[] ssa={"x","y"};
    int s=0; for(int k=0;k<3;k++){ s+=ba[k]+sa[k]+ca[k]+ia[k]+(za[k]?1:0); }
    System.out.println(s); System.out.println(la[2]+fa[1]+da[1]); System.out.println(m[1][2]+ssa[1].length());
  }
  static void objects(){
    Box b=new Box(); b.lv=5; b.dv=1.5; b.fv=2.5f; b.s="hi"; b.next=new Box();
    b.lv++; ++b.lv; b.lv+=3; b.dv++; b.fv++; b.next.lv=b.lv*2;
    System.out.println(b.lv+" "+b.dv+" "+b.fv+" "+b.s+" "+b.next.lv);
    Shape sh=new Rect(3,4); System.out.println(sh.area()+" "+sh.twice());
    Object o=sh; System.out.println(o instanceof Shape); System.out.println(((Rect)o).w);
  }
  static void fields(){
    si++; si+=5; sl++; sl*=3; sd+=1.25; sf-=0.5f; ss="q"+si;
    System.out.println(si+" "+sl+" "+sd+" "+sf+" "+ss);
  }
  static void excs(){
    try { int z=0; System.out.println(10/z); } catch(ArithmeticException e){ System.out.println("AE"); }
    try { int[] a=new int[2]; System.out.println(a[5]); } catch(IndexOutOfBoundsException e){ System.out.println("IOOBE"); }
    try { Object[] a=new String[1]; a[0]=Integer.valueOf(1); } catch(ArrayStoreException e){ System.out.println("ASE"); }
    try { throw new MyEx(42); } catch(MyEx e){ System.out.println("ME"+e.code); }
    try { String s=null; System.out.println(s.length()); } catch(NullPointerException e){ System.out.println("NPE"); }
    try { Object o="s"; Integer i=(Integer)o; System.out.println(i); } catch(ClassCastException e){ System.out.println("CCE"); }
  }
  public static void main(String[] args){
    int s=0; for(int i=0;i<200;i++){ s += arith(i+3,i+7,i+11); s ^= sw(i%8); s += lsw(i%5==0?1000:7); }
    System.out.println(s);
    long ls=0; for(int i=0;i<100;i++) ls += larith(i*1000000L+7, i*3+1); System.out.println(ls);
    System.out.println(fact(10)+" "+fib(20));
    System.out.println(sw(2)+" "+sw(5)+" "+sw(9)+" "+sc(1)+sc(2)+sc(5)+lsw(-500));
    System.out.println(fcmp(1.5f,2.5f)+fcmp(2.5f,2.5f)+fcmp(3.5f,2.5f)+fcmp(Float.NaN,1.0f));
    System.out.println(dcmp(1.5,2.5)+dcmp(2.5,2.5)+dcmp(3.5,2.5)+dcmp(Double.NaN,1.0));
    System.out.println(lcmp(1L,2L)+lcmp(2L,2L)+lcmp(3L,2L)+lcmp(-1L,3L));
    conversions(); arrays(); objects(); fields(); excs();
    for(int i=0;i<50;i++){ fields(); }
    System.out.println(args.length);
  }
}

