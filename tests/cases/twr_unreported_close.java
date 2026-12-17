class TwrCloseEx implements AutoCloseable {
    public void close() throws Exception {
        System.out.println("close");
    }
}

public class twr_unreported_close {
    public static void main(String[] args) {
        try (TwrCloseEx r = new TwrCloseEx()) {
            System.out.println("body");
        }
    }
}