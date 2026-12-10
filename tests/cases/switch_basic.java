public class SwitchBasic {
  public static void main(String[] args) {
    int x = 2;
    switch (x) {
      case 1: System.out.println(1); break;
      case 2: System.out.println(2); break;
      case 3: System.out.println(3); break;
      default: System.out.println(0);
    }
    switch (x) {
      case 1: System.out.println(10);
      case 2: System.out.println(20);
      case 3: System.out.println(30); break;
      default: System.out.println(99);
    }
    int y = 99;
    switch (y) {
      case 1: System.out.println(1); break;
      default: System.out.println(7);
    }
    boolean t = false;
    switch (t) {
      case 0: System.out.println(40); break;
      case 1: System.out.println(41); break;
    }
  }
}