class TwrReassignRes implements AutoCloseable {
    public void close() {
    }
}

public class twr_resource_reassign {
    public static void main(String[] args) {
        try (TwrReassignRes r = new TwrReassignRes()) {
            r = null;
        }
    }
}