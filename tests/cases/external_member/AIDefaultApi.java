public interface AIDefaultApi {
    default String greet() {
        return "iface-default";
    }

    static int kind() {
        return 3;
    }
}
