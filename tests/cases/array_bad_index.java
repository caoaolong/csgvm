public class ArrayBadIndex {
    public static void main(String[] args) {
        int[] a = new int[2];
        a[true] = 1;
    }
}
