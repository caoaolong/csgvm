public class ArgsEmpty {
    public static void main(String[] args) {
        System.out.println(args.length);
        if (args.length == 0) { System.out.println(0); } else { System.out.println(1); }
    }
}
