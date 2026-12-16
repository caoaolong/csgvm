public class CallGenericInfer {
    public static void main(String[] args) {
        String name = AGenericApi.identity("generic");
        System.out.println(name.length());

        AGenericApi api = new AGenericApi();
        String echo = api.echo("echo");
        System.out.println(echo);
    }
}
