public class SwitchSparse {
  public static void main(String[] args) {
    int k = 100;
    switch (k) {
      case 1: System.out.println(1); break;
      case 100: System.out.println(100); break;
      case 1000: System.out.println(1000); break;
      default: System.out.println(-1);
    }
    switch (1) {
      case 1: System.out.println(11); break;
      case 100: System.out.println(22); break;
      case 1000: System.out.println(33); break;
    }
  }
}