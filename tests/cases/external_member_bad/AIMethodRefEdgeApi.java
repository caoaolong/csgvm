public interface AIMethodRefEdgeApi {
    default String open() {
        return "open";
    }

    private String secret() {
        return "secret";
    }

    static int code() {
        return 7;
    }
}
