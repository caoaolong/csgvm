public class InstanceMethod {
    public int x = 20;
    public int getX() { return x; }
    public void setX(int v) { this.x = v; }
    public int bump() { return getX() + 1; }
    public static void main(String[] args) {
        InstanceMethod d = new InstanceMethod();
        System.out.println(d.getX());
        d.setX(41);
        System.out.println(d.bump());
    }
}