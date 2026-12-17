import java.lang.annotation.*;

@Retention(RetentionPolicy.RUNTIME)
@interface AnnNested { String tag() default "t"; }

enum AnnMode { A, B }

@Retention(RetentionPolicy.RUNTIME)
@Target({ElementType.TYPE, ElementType.FIELD, ElementType.METHOD, ElementType.PARAMETER})
@interface AnnColor {
  int value() default 3;
  long big() default 9000000000L;
  boolean flag() default true;
  char ch() default 'A';
  byte b() default 7;
  short sh() default 9;
  float f() default 1.5f;
  double d() default 2.5;
  String name() default "def";
  AnnMode mode() default AnnMode.B;
  int[] nums() default {1, 2};
  AnnNested nested() default @AnnNested;
}

@AnnColor(value = AnnotationModel.BASE + 1, name = "hi", mode = AnnMode.A,
          nums = {4, 5, 6}, nested = @AnnNested(tag = "z"))
public class AnnotationModel {
  static final int BASE = 7;
  @AnnColor(2) public int f;
  @AnnColor(value = 3, flag = false)
  void m(@AnnColor(4) int x) {}
  public static void main(String[] a) {
    System.out.println(BASE + 1);
    System.out.println(AnnMode.A.name());
    System.out.println("z");
  }
}
