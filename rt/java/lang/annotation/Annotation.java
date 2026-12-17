package java.lang.annotation;
public interface Annotation {
    Object annotationType();
    boolean equals(Object obj);
    int hashCode();
    String toString();
}
