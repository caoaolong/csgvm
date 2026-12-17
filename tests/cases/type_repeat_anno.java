import java.lang.annotation.*;

@Retention(RetentionPolicy.RUNTIME)
@Target({ElementType.FIELD, ElementType.METHOD, ElementType.PARAMETER,
         ElementType.TYPE_USE})
@interface Mark {}

@Retention(RetentionPolicy.RUNTIME)
@Target(ElementType.TYPE_USE)
@interface Use {}

@Retention(RetentionPolicy.RUNTIME)
@Repeatable(Tags.class)
@interface Tag { String value(); }

@Retention(RetentionPolicy.RUNTIME)
@interface Tags { Tag[] value(); }

public class TypeRepeatAnno {
  @Mark int markedField;
  @Use String typeOnlyField;
  @Tag("a") @Tag("b") int repeatedField;

  @Mark void m(@Use int typeParam, @Mark String bothParam) {}

  public static void main(String[] args) {
    System.out.println("ok");
  }
}
